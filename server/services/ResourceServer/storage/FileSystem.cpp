#include "storage/FileSystem.h"

#include <functional>
#include <memory>
#include <string>
#include <utility>

//上传按文件名选定写盘线程，让同一个资源的磁盘写入顺序可控。

namespace {
constexpr int kFileWorkerCount = 4; //按文件名分派的落盘线程数
constexpr int kDownloadWorkerCount = 2; //按文件名分派的下载线程数
}

FileSystem::FileSystem()
{
	//上传与下载分开建池：下载只读，和落盘互不阻塞
	for (int i = 0; i < kFileWorkerCount; ++i)
		_file_workers.push_back(std::make_shared<FileWorker>()); //落盘线程
	for (int i = 0; i < kDownloadWorkerCount; ++i)
		_download_workers.push_back(std::make_shared<DownloadWorker>()); //只读下载线程
}

FileSystem::~FileSystem()
{
	Stop(); //析构时join所有线程
}

bool FileSystem::PostUploadTask(std::shared_ptr<FileTask> task)
{
	if (_file_workers.empty())
		return false;
	auto index = std::hash<std::string>{}(task->_name) % _file_workers.size(); //同名固定同一线程
	return _file_workers[index]->PostTask(std::move(task)); //移动所有权入队
}

bool FileSystem::PostDownloadTask(std::shared_ptr<DownloadTask> task)
{
	if (_download_workers.empty())
		return false;
	auto index = std::hash<std::string>{}(task->_name) % _download_workers.size(); //同一文件顺序读
	//将读取任务交给分配到的工作线程，资源套接字无需等待读盘。
	return _download_workers[index]->PostTask(std::move(task));
}

void FileSystem::Stop()
{
	for (auto& worker : _file_workers)
		worker->Stop(); //先停上传
	for (auto& worker : _download_workers)
		worker->Stop(); //再停下载
}
