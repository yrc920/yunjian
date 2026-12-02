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

	std::thread _work_thread;
	std::deque<std::shared_ptr<DownloadTask>> _task_que;
	bool _last_small = false;
	std::atomic<bool> _b_stop{false};
	std::mutex _mtx;
	std::condition_variable _cv;
};
