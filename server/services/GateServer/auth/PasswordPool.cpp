#include "auth/PasswordPool.h"

#include "config/ConfigMgr.h"
#include "logging/Log.h"

#include <cstddef>
#include <cstdlib>
#include <exception>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

namespace {
constexpr int kDefaultPasswordThreads = 2;
constexpr int kDefaultPasswordQueue = 128;

std::size_t ReadCount(const char* key, int fallback, int max_value)
{
	const std::string value = ConfigMgr::Inst().GetValue("Password", key);
	if (value.empty())
		return static_cast<std::size_t>(fallback);
	const int parsed = std::atoi(value.c_str());
	if (parsed <= 0)
		return static_cast<std::size_t>(fallback);
	return static_cast<std::size_t>(parsed > max_value ? max_value : parsed);
}
}

PasswordPool& PasswordPool::Instance()
{
	static PasswordPool pool(ReadCount("Threads", kDefaultPasswordThreads, 8),
	    ReadCount("QueueLimit", kDefaultPasswordQueue, 256));
	return pool;
}

PasswordPool& PasswordPool::Mail()
{
	static PasswordPool pool(2, 8);
	return pool;
}

PasswordPool::PasswordPool(std::size_t threads, std::size_t queue_limit) : _queue_limit(queue_limit)
{
	for (std::size_t i = 0; i < threads; ++i)
		_threads.emplace_back(&PasswordPool::Loop, this);
}

PasswordPool::~PasswordPool()
{
	Stop();
}

bool PasswordPool::Post(std::function<void()> task)
{
	{
		std::lock_guard<std::mutex> lock(_mutex);
		if (_stop)
			return false;
		if (_tasks.size() >= _queue_limit)
			return false; //队列满：让调用方回可重试错误，不在这里阻塞 IO 线程
		_tasks.push_back(std::move(task));
	}
	_cv.notify_one();
	return true;
}

void PasswordPool::Stop()
{
	{
		std::lock_guard<std::mutex> lock(_mutex);
		if (_stop)
			return; //重复调用只停一次
		_stop = true;
	}
	_cv.notify_all();
	for (auto& thread : _threads) {
		if (thread.joinable())
			thread.join(); //线程会先把队列里剩余任务处理完
	}
	_threads.clear();
}

void PasswordPool::Loop()
{
	for (;;) {
		std::function<void()> task;
		{
			std::unique_lock<std::mutex> lock(_mutex);
			_cv.wait(lock, [this] { return _stop || !_tasks.empty(); });
			if (_tasks.empty())
				return; //已停服且没有待处理任务
			task = std::move(_tasks.front());
			_tasks.pop_front();
		}
		try {
			task();
		} catch (std::exception& e) {
			//单个任务失败不能带走工作线程，响应由任务自己回投
			Log::Error() << "[password] task failed: " << e.what();
		}
	}
}
