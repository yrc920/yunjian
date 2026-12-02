#pragma once
//口令哈希线程池
//
//Argon2id 单次占 64 MiB 内存，Release 下约 40 ms、Debug 下约 1 s。
//GateServer 的 io_context 只有一个线程，直接在 IO 线程里做哈希会把
//所有 HTTP 请求（包括验证码、心跳）一起卡住，因此哈希必须挪到独立线程。
//
//并发数由 [Password] Threads 决定（默认 2）：每个线程峰值 64 MiB，
//线程数就是同时进行的哈希数，也是内存上界的除数。

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

class PasswordPool
{
public:
	static PasswordPool& Instance();
	static PasswordPool& Mail();

	//投递一个哈希任务；队列满返回 false，调用方应立刻回可重试错误
	bool Post(std::function<void()> task);
	void Stop(); //处理完队列中剩余任务后回收线程

private:
	//按并发数和排队上限启动密码工作线程。
	PasswordPool(std::size_t threads, std::size_t queue_limit);
	~PasswordPool();
	PasswordPool(const PasswordPool&) = delete;
	PasswordPool& operator=(const PasswordPool&) = delete;

	void Loop(); //从等待队列取任务，释放队列锁再计算密码。

	std::size_t _queue_limit; //最多可等待的任务数，超出由网关提示稍后重试。
	std::deque<std::function<void()>> _tasks; //等待执行的密码校验与哈希任务。
	std::mutex _mutex; //保护任务队列和停机标志。
	std::condition_variable _cv; //任务提交或停机时唤醒工作线程。
	std::vector<std::thread> _threads; //限制高内存开销的哈希任务并发数。
	bool _stop{false}; //停止接收任务，通知工作线程退出。
};
