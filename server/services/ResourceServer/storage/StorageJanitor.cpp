#include "storage/StorageJanitor.h"

#include "config/ConfigMgr.h"
#include "logging/Log.h"
#include "protocol/ResourceFrame.h"
#include "storage/MysqlDao.h"
#include "storage/StoragePath.h"

#include <boost/filesystem.hpp>
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <mutex>
#include <string>
#include <thread>

//回收从小批量文件开始。清理前重新核对活跃上传和数据库引用。

namespace {
constexpr int kDefaultStaleHours = 24;
constexpr int kDefaultSweepMinutes = 60;

int ReadPositive(const char* key, int fallback)
{
	const std::string value = ConfigMgr::Inst().GetValue("Storage", key);
	if (value.empty())
		return fallback;
	const int parsed = std::atoi(value.c_str());
	return parsed > 0 ? parsed : fallback; //非法配置退回默认值，不因配置写错停掉清理
}

//每轮限制目录步数和数据库查询量；下一轮从迭代器的位置继续。
void Sweep(const boost::filesystem::path& root,
    boost::filesystem::recursive_directory_iterator& cursor, int stale_hours, int orphan_hours)
{
	boost::system::error_code ec;
	const boost::filesystem::recursive_directory_iterator end;
	if (cursor == end)
		cursor = boost::filesystem::recursive_directory_iterator(root, ec);

	const auto now = std::time(nullptr); //记录本次处理的时刻，用于下面的比较或入库。
	int checked = 0;
	for (int visited = 0; cursor != end && !ec && visited < 4096 && checked < 128; ++visited) {
		const auto path = cursor->path();
		cursor.increment(ec);
		const auto owner_dir = path.parent_path();
		if (owner_dir.parent_path() != root)
			continue;
		const auto directory_name = owner_dir.filename().string();
		int owner = 0;
		const auto stop = directory_name.data() + directory_name.size();
		const auto parsed = std::from_chars(directory_name.data(), stop, owner);
		if (parsed.ec != std::errc() || parsed.ptr != stop || owner <= 0)
			continue;

		boost::system::error_code error;
		//只把普通文件当成可以处理的附件。
		if (!boost::filesystem::is_regular_file(boost::filesystem::symlink_status(path, error)) ||
		    error)
			continue;
		const auto name = path.filename().string();
		const auto suffix = name.size() > 38 ? name.size() - 5 : 0;
		const bool partial = suffix > 33 && name.compare(suffix, 5, kUploadPartSuffix) == 0 &&
		                     name[suffix - 33] == '.' &&
		                     resource_frame::IsMd5(name.substr(suffix - 32, 32));
		const auto final_name = partial ? name.substr(0, suffix - 33) : name;
		if (!resource_frame::IsSafeName(final_name))
			continue;
		const auto age = static_cast<long long>(partial ? stale_hours : orphan_hours) * 3600;
		const auto expired = [&] {
			const auto written = boost::filesystem::last_write_time(path, error);
			return !error && static_cast<long long>(now - written) >= age;
		};
		if (!expired())
			continue;

		//接收文件、已有资源的复用和清理使用同一份路径锁。
		std::unique_lock<std::mutex> lock(StoragePathLock(owner, final_name), std::try_to_lock);
		if (!lock || !expired())
			continue;
		++checked;
		if (MysqlDao::GetInstance()->HasResourceReference(owner, name))
			continue;
		//释放不再需要的本机文件。
		if (boost::filesystem::remove(path, error))
			Log::Info() << "[janitor] removed " << (partial ? "partial" : "unreferenced")
			            << " resource " << path.string();
	}
}

}

StorageJanitor::~StorageJanitor()
{
	Stop();
}

void StorageJanitor::Start()
{
	//启动资源目录巡检线程。
	if (_thread.joinable())
		return;
	_thread = std::thread(&StorageJanitor::Loop, this);
}

void StorageJanitor::Stop()
{
	{
		std::lock_guard<std::mutex> lock(_mutex);
		//用原子交换认领这次收尾，重复路径看见已经置位。
		if (_stop.exchange(true))
			return; //已经停过
	}
	_cv.notify_all();
	if (_thread.joinable())
		_thread.join();
}

void StorageJanitor::Loop()
{
	const int stale_hours = ReadPositive("StaleUploadHours", kDefaultStaleHours);
	const int orphan_hours = ReadPositive("OrphanGraceHours", 48);
	const auto storage =
	    boost::filesystem::absolute(ConfigMgr::Inst().GetStoragePath()).lexically_normal();
	boost::filesystem::recursive_directory_iterator cursor;
	const int sweep_minutes = ReadPositive("SweepMinutes", kDefaultSweepMinutes);

	//首次很快扫一遍：把上次进程崩溃留下的半成品清掉，之后按配置间隔巡检
	auto interval = std::chrono::seconds(30);

	std::unique_lock<std::mutex> lock(_mutex);
	while (!_stop.load()) {
		_cv.wait_for(lock, interval, [this] { return _stop.load(); });
		if (_stop.load())
			break;

		lock.unlock(); //扫描可能很慢，不能占着锁阻塞 Stop
		try {
			Sweep(storage, cursor, stale_hours, orphan_hours);
		} catch (std::exception& e) {
			Log::Error() << "[janitor] sweep failed: " << e.what();
		}
		lock.lock(); //重新取得共享状态的锁。

		interval = std::chrono::minutes(sweep_minutes);
	}
}
