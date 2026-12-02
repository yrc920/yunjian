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
	bool UpdateAvatarInfo(int uid, const std::string& name); //头像落盘后更新账号资料和相关缓存。

	std::thread _work_thread; //按顺序处理分到本线程的文件分片。
	std::queue<std::shared_ptr<FileTask>> _task_que; //等待写入的上传分片。
	std::atomic<bool> _b_stop{false}; //停止接收新分片，唤醒线程收尾。
	std::mutex _mtx; //保护生产者与写盘线程共用的队列。
	std::condition_variable _cv; //有待写分片或停机时唤醒工作线程。
};
