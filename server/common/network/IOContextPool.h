#pragma once
//io_context 线程池：每个 io_context 独占一个工作线程，按轮询取用
//

#include "util/Singleton.h"

#include <boost/asio.hpp>
#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

class IOContextPool : public Singleton<IOContextPool>
{
	friend Singleton<IOContextPool>;

public:
	using IOContext = boost::asio::io_context;
	//work guard 让 io_context 在没有任务时也保持运行
	using Work = boost::asio::executor_work_guard<boost::asio::io_context::executor_type>;
	using WorkPtr = std::unique_ptr<Work>;

	IOContextPool(const IOContextPool&) = delete;
	IOContextPool& operator=(const IOContextPool&) = delete;
	~IOContextPool(); //销毁线程池前，确保各事件循环都停止运行。

	boost::asio::io_context& GetIOContext(); //轮询取一个事件循环
	void Stop(); //停止事件循环，丢弃未执行的回调
	//释放保活对象，处理完已投递的回调后等待线程退出（正常停服用这个）
	void StopAfterDrain();

private:
	//创建固定数量的循环，每个循环对应一条工作线程。
	explicit IOContextPool(std::size_t size = std::thread::hardware_concurrency());

	std::vector<IOContext> _ioContexts; //给各连接分配的执行上下文。
	std::vector<WorkPtr> _works; //无待处理回调时维持对应循环存活。
	std::vector<std::thread> _threads; //执行 io_context::run 的线程。
	std::size_t _nextIOContext; //下一次轮询取用的位置，由接入线程推进。
};
