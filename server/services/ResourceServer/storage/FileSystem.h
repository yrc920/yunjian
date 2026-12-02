#pragma once
//文件线程池：上传按文件名分派落盘，下载按文件名分派读取
//

#include "storage/DownloadWorker.h"
#include "storage/FileTask.h"
#include "storage/FileWorker.h"
#include "util/Singleton.h"

#include <memory>
#include <vector>

//封装文件工作线程的分派。相同上传目标按固定顺序写，读取任务独立调度。

class FileSystem : public Singleton<FileSystem>
{
	friend Singleton<FileSystem>;

public:
	~FileSystem();

	bool PostUploadTask(std::shared_ptr<FileTask> task); //按文件名分派到落盘线程
	bool PostDownloadTask(std::shared_ptr<DownloadTask> task); //按文件名分派到下载线程
	void Stop(); //停止所有文件线程

private:
	FileSystem();

	std::vector<std::shared_ptr<FileWorker>> _file_workers; //上传落盘
	std::vector<std::shared_ptr<DownloadWorker>> _download_workers; //只读下载
};
