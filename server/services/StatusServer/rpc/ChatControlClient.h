#pragma once
//状态服务到聊天实例的控制链路：只用于通知旧连接下线
//与消息转发无关，调用失败不影响租约状态，续租会在下个周期兜底
//

#include "message.grpc.pb.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <grpcpp/grpcpp.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

class ChatControlClient
{
public:
	static ChatControlClient& Inst();

	//异步投递踢人任务：按旧连接的 session_id 精确定位，失败不影响新租约
	void KickAsync(const std::string& host, int port, int uid, long long epoch,
	    const std::string& session_id, int reason);
	void Shutdown(); //等待已投递的任务处理完再退出

private:
	ChatControlClient();
	~ChatControlClient();
	ChatControlClient(const ChatControlClient&) = delete;
	ChatControlClient& operator=(const ChatControlClient&) = delete;

	//按会话 ID 和租约世代号执行一次断开通知。
	bool Kick(const std::string& host, int port, int uid, long long epoch,
	    const std::string& session_id, int reason);
	//按远端地址复用 ChatService 客户端。
	std::shared_ptr<message::ChatService::Stub> StubFor(const std::string& address);
	void WorkerLoop(); //等待断开任务，并在队列锁之外执行 RPC。

	struct Task {
		std::string host;
		int port = 0;
		int uid = 0;
		long long epoch = 0;
		std::string session_id;
		int reason = 0;
	};

	std::mutex _stub_mutex; //保护地址到 Stub 的缓存。
	//按聊天实例地址复用的 RPC 对象。
	std::map<std::string, std::shared_ptr<message::ChatService::Stub>> _stubs;

	std::mutex _queue_mutex; //保护通知任务的入队和取出。
	std::condition_variable _queue_cv; //有通知待发或开始退出时唤醒工作线程。
	std::deque<Task> _tasks; //等待发给聊天实例的断开通知。
	std::atomic<bool> _stop{false}; //已经进入停机流程，不再接收新的通知。
	std::thread _worker; //实际发起 RPC 的线程，网关和租约接口无需等它完成。
};
