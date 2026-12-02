#pragma once
//消息归档：把超过保留期的聊天记录搬到 chat_message_archive
//
//只在 ChatServer 启动后跑：默认 24 小时一次，分批搬运，避免长事务与
//一次性大删除把表锁住。两个实例同时运行也安全——按 message_id 分批 +
//INSERT IGNORE，谁先搬谁生效，不会重复。
//

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

class ArchiveJanitor
{
public:
	ArchiveJanitor() = default;
	~ArchiveJanitor();

	ArchiveJanitor(const ArchiveJanitor&) = delete;
	ArchiveJanitor& operator=(const ArchiveJanitor&) = delete;

	void Start(); //启动归档线程，等待配置中的首次检查时间。
	void Stop(); //幂等

private:
	void Loop(); //按保留天数和批量限制搬移消息，两轮之间等待可取消。

	std::atomic<bool> _stop{false}; //归档线程收到停机要求后停止安排下一批。
	std::mutex _mutex; //配合条件变量管理两次归档之间的等待。
	std::condition_variable _cv; //停服时打断定时等待。
	std::thread _thread; //单独执行批量归档，避免和接入线程争用事件循环。
};
