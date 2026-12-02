#pragma once
//下载线程：读取指定分片，原始字节交给逻辑线程组帧
//

#include "storage/FileTask.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

class DownloadWorker
{
public:
	DownloadWorker();
	~DownloadWorker();

	bool PostTask(std::shared_ptr<DownloadTask> task); //入队一个下载请求
	void Stop(); //停止并join

private:
	void TaskCallback(std::shared_ptr<DownloadTask> task); //按seq读一片并回调

	std::thread _work_thread; //在资源 IO 线程之外读取磁盘分片。
	std::deque<std::shared_ptr<DownloadTask>> _task_que; //待取的下载任务，取出后才打开文件。
	bool _last_small = false; //记录上轮是否取了小资源，避免其他下载一直让位。
	std::atomic<bool> _b_stop{false}; //停机后停止接收下载任务。
	std::mutex _mtx; //保护下载队列和调度标记。
	std::condition_variable _cv; //有任务或停机时唤醒读取线程。
};
