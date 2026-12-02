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

//工作线程取到任务后释放队列锁，再进行高内存开销的口令运算。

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
	//按网关配置建立密码任务池，之后请求复用同一份队列。
	static PasswordPool pool(ReadCount("Threads", kDefaultPasswordThreads, 8),
	    ReadCount("QueueLimit", kDefaultPasswordQueue, 256));
	return pool;
}

PasswordPool& PasswordPool::Mail()
{
	static PasswordPool pool(2, 8); //验证码发信有单独的工作队列，不抢占密码哈希的并发位。
	return pool;
}

PasswordPool::PasswordPool(std::size_t threads, std::size_t queue_limit) : _queue_limit(queue_limit)
{
	//保存任务容量，并按配置启动固定数量的消费者。
	for (std::size_t i = 0; i < threads; ++i)
		_threads.emplace_back(&PasswordPool::Loop, this);
}

PasswordPool::~PasswordPool()
{
	Stop(); //释放线程池前等所有工作线程退出。
}

bool PasswordPool::Post(std::function<void()> task)
{
	{
		std::lock_guard<std::mutex> lock(_mutex);
		if (_stop)
			return false;
		//队列达到设定上限，按下面的分支处理积压。
		if (_tasks.size() >= _queue_limit)
			return false; //队列满：让调用方回可重试错误，不在这里阻塞 IO 线程
		_tasks.push_back(std::move(task)); //追加到任务队列。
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
