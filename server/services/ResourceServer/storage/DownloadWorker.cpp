#include "storage/DownloadWorker.h"

#include "config/ConfigMgr.h"
#include "protocol/Protocol.h"

#include <algorithm>
#include <boost/filesystem.hpp>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <json/json.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

//读取分片是磁盘任务。小文件和其他下载交替取用，避免其中一方长期等不到处理。

namespace {

void PaceDownload(std::size_t bytes)
{
	static const int kibPerSecond = [] {
		const auto configured = ConfigMgr::Inst().GetValue("Storage", "DownloadKiBps");
		int rate = 0;
		const auto stop = configured.data() + configured.size();
		const auto parsed = std::from_chars(configured.data(), stop, rate);
		return parsed.ec == std::errc() && parsed.ptr == stop ? rate : 0;
	}();
	if (kibPerSecond <= 0)
		return;

	using Clock = std::chrono::steady_clock;
	static std::mutex mutex;
	static auto next = Clock::now();
	Clock::time_point sendAt;
	{
		std::lock_guard<std::mutex> lock(mutex);
		sendAt = std::max(Clock::now(), next);
		next = sendAt + std::chrono::microseconds(bytes * 1000000LL / (1024LL * kibPerSecond));
	}
	std::this_thread::sleep_until(sendAt);
}

//下载结果：头部字段放 Json，分片原始字节单独传，由逻辑层拼成二进制帧
void FinishDownload(const std::shared_ptr<DownloadTask>& task, int error,
    const std::string& data = std::string(), long long current_size = 0, long long total_size = 0,
    bool last = false)
{
	Json::Value result;
	result["error"] = error;
	if (error == ErrorCodes::Success) {
		result["current_size"] = Json::Int64(current_size); //本片结束偏移
		result["total_size"] = Json::Int64(total_size); //文件总大小
		result["is_last"] = last; //本片是否已经读到文件尾
	}
	if (task->_callback)
		task->_callback(result, data);
}

}

DownloadWorker::DownloadWorker()
{
	_work_thread = std::thread([this]() { //下载线程与上传线程分开，只读文件
		while (!_b_stop.load()) {
			std::unique_lock<std::mutex> lock(_mtx);
			_cv.wait(lock, [this] {
				return _b_stop.load() || !_task_que.empty(); //有任务或停服才醒
			});

			if (_b_stop.load())
				break;

			auto selected = std::find_if(_task_que.begin(), _task_que.end(),
			    [this](const auto& task) { return task->_small != _last_small; });
			if (selected == _task_que.end())
				selected = _task_que.begin();
			auto task = std::move(*selected);
			_last_small = task->_small;
			_task_que.erase(selected); //移除任务队列。
			lock.unlock(); //读文件不占队列锁

			TaskCallback(task); //按seq读一片
		}
	});
}

DownloadWorker::~DownloadWorker()
{
	Stop();
}

bool DownloadWorker::PostTask(std::shared_ptr<DownloadTask> task)
{
	{
		std::lock_guard<std::mutex> lock(_mtx);
		if (_b_stop.load() || _task_que.size() >= 16)
			return false;
		_task_que.push_back(std::move(task)); //追加到任务队列。
	}
	_cv.notify_one(); //唤醒下载线程
	return true;
}

void DownloadWorker::Stop()
{
	//用原子交换认领这次收尾，重复路径看见已经置位。
	if (_b_stop.exchange(true))
		return; //已经停过
	_cv.notify_all();
	if (_work_thread.joinable())
		_work_thread.join(); //等当前文件读完
}

void DownloadWorker::TaskCallback(std::shared_ptr<DownloadTask> task)
{
	boost::system::error_code ec;
	//从文件系统获取实际大小。
	const auto total_size = static_cast<long long>(boost::filesystem::file_size(task->_path, ec));
	if (ec) { //文件不存在或无权访问
		FinishDownload(task, ResourceError::FileNotExists);
		return;
	}

	//seq从1开始；offset已经到文件尾说明客户端请求越界
	const long long offset = static_cast<long long>(task->_seq - 1) * wire::fileChunkBytes;
	if (task->_seq < 1 || offset >= total_size) {
		FinishDownload(task, ResourceError::FileOffsetInvalid); //偏移不合法，重试同一seq也不会成功
		return;
	}

	const long long remain = total_size - offset; //最后一片可能不足 64KB，读取长度取剩余字节数
	const std::size_t read_len =
	    static_cast<std::size_t>(std::min<long long>(wire::fileChunkBytes, remain));

	std::ifstream infile(task->_path, std::ios::binary); //只读打开，不改变文件
	if (!infile) {
		FinishDownload(
		    task, ResourceError::FileReadPermissionFailed); //存在但打不开，属于读权限问题
		return;
	}

	infile.seekg(offset, std::ios::beg); //跳到本片起始位置
	std::string data(read_len, '\0'); //预分配读取缓冲
	infile.read(data.data(), static_cast<std::streamsize>(read_len));
	if (!infile) { //文件被截断或IO错误
		FinishDownload(task, ResourceError::FileReadPermissionFailed);
		return;
	}

	const bool last = offset + static_cast<long long>(read_len) >= total_size; //是否读到文件尾
	PaceDownload(read_len);
	FinishDownload(task, ErrorCodes::Success, data, offset + static_cast<long long>(read_len),
	    total_size, last); //原始字节与偏移一起回给逻辑线程
}
