#pragma once
//落盘线程：按文件名分派，同一文件的多个分片串行写入
//

#include "storage/FileTask.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

class FileWorker
{
public:
	FileWorker();
	~FileWorker();

	bool PostTask(std::shared_ptr<FileTask> task); //入队一个分片
	void Stop(); //停止并join

private:
	void TaskCallback(std::shared_ptr<FileTask> task); //解码、写盘、推进进度
	bool UpdateAvatarInfo(int uid, const std::string& name);

	std::thread _work_thread;
	std::queue<std::shared_ptr<FileTask>> _task_que;
	std::atomic<bool> _b_stop{false};
	std::mutex _mtx;
	std::condition_variable _cv;
};
