#pragma once
//单个逻辑线程：从自己的队列取消息并调用注册的处理器
//

#include "transport/CSession.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>

using ResourceCallback =
    std::function<void(std::shared_ptr<CSession>, std::uint16_t, const std::string&)>;

class LogicWorker
{
public:
	LogicWorker();
	~LogicWorker();

	bool PostTask(std::shared_ptr<LogicNode> task); //投递一帧到本线程
	void Stop(); //停止并join

private:
	void TaskCallback(std::shared_ptr<LogicNode> task); //取包体并查处理函数
	void RegisterCallbacks(); //建立消息ID到处理器的映射

	std::thread _work_thread; //消费这个分片收到的资源协议帧。
	std::queue<std::shared_ptr<LogicNode>> _task_que; //只由本worker线程消费
	std::atomic<bool> _b_stop{false}; //停止接受待处理的资源请求。
	std::mutex _mtx; //保护入队、取任务和停止之间的顺序。
	std::condition_variable _cv; //收到协议帧或开始关闭时通知逻辑线程。
	std::unordered_map<std::uint16_t, ResourceCallback> _handlers; //消息ID -> 处理函数
};
