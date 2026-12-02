#include "storage/ArchiveJanitor.h"

#include "config/ConfigMgr.h"
#include "logging/Log.h"
#include "storage/MysqlDao.h"

#include <chrono>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <string>
#include <thread>

//归档窗口和批量大小来自配置，单次处理失败后留给下一个周期重试。

namespace {
constexpr int kDefaultArchiveRetentionDays = 365;
constexpr int kDefaultArchiveIntervalHours = 24;
constexpr int kDefaultArchiveBatch = 2000;
constexpr int kDefaultArchiveFirstDelaySeconds = 300;

int ReadPositive(const char* key, int fallback)
{
	const std::string value = ConfigMgr::Inst().GetValue("Archive", key);
	if (value.empty())
		return fallback;
	const int parsed = std::atoi(value.c_str());
	return parsed >= 0 ? parsed : fallback; //0 在这里是合法值（比如保留当天），只挡负数
}

bool Enabled()
{
	const std::string value = ConfigMgr::Inst().GetValue("Archive", "Enabled");
	if (value.empty())
		return true;
	return value != "0"; //只有显式写 0 才关闭，配置写错时保持开启
}
}

ArchiveJanitor::~ArchiveJanitor()
{
	Stop();
}

void ArchiveJanitor::Start()
{
	//启动归档线程，等待配置中的首次检查时间。
	if (_thread.joinable())
		return;
	_thread = std::thread(&ArchiveJanitor::Loop, this);
}

void ArchiveJanitor::Stop()
{
	{
		std::lock_guard<std::mutex> lock(_mutex);
		//用原子交换认领这次收尾，重复路径看见已经置位。
		if (_stop.exchange(true))
			return;
	}
	_cv.notify_all();
	if (_thread.joinable())
		_thread.join();
}

void ArchiveJanitor::Loop()
{
	if (!Enabled())
		return;

	const int retention_days = ReadPositive("RetentionDays", kDefaultArchiveRetentionDays);
	const int interval_hours = ReadPositive("IntervalHours", kDefaultArchiveIntervalHours);
	const int batch = ReadPositive("BatchSize", kDefaultArchiveBatch);
	if (batch <= 0 || interval_hours <= 0) {
		Log::Error() << "[archive] invalid batch/interval, janitor disabled";
		return;
	}

	//启动后先等一会儿再跑第一次：避开启动时的高频数据库操作；
	//批量重启（发版、扩容）时也不会所有实例同时开始搬
	const int first_delay = ReadPositive("FirstDelaySeconds", kDefaultArchiveFirstDelaySeconds);
	auto interval = std::chrono::seconds(first_delay > 0 ? first_delay : 1);

	std::unique_lock<std::mutex> lock(_mutex);
	while (!_stop.load()) {
		_cv.wait_for(lock, interval, [this] { return _stop.load(); });
		if (_stop.load())
			break;

		lock.unlock(); //搬运可能持续很久，不能占着锁阻塞 Stop
		try {
			const long long archived =
			    MysqlDao::GetInstance()->ArchiveChatMessages(retention_days, batch);
			if (archived > 0) {
				Log::Info() << "[archive] moved " << archived << " messages older than "
				            << retention_days << " days";
			} else if (archived < 0) {
				Log::Error() << "[archive] archive run failed, will retry next interval";
			}
		} catch (std::exception& e) {
			Log::Error() << "[archive] run failed: " << e.what();
		}
		lock.lock(); //重新取得共享状态的锁。

		interval = std::chrono::hours(interval_hours);
	}
}
