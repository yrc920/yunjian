#pragma once
//存储清理：定期删除上传中断留下的 .part 文件
//
//只处理带 .part 后缀的文件，已完成的资源永远不会被它碰到；
//首次启动 30 秒后先扫一遍，之后按 [Storage] SweepMinutes 巡检。
//

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

class StorageJanitor
{
public:
	StorageJanitor() = default;
	~StorageJanitor();

	StorageJanitor(const StorageJanitor&) = delete;
	StorageJanitor& operator=(const StorageJanitor&) = delete;

	void Start(); //启动资源目录巡检线程。
	void Stop(); //幂等：重复调用只做一次

private:
	//分批清理停滞上传和可回收文件，避免整轮扫描长时间占用磁盘。
	void Loop();

	std::atomic<bool> _stop{false}; //停机后尽快结束下一次巡检。
	std::mutex _mutex; //配合条件变量控制巡检等待。
	std::condition_variable _cv; //退出时打断等待，无需等到下个检查周期。
	std::thread _thread; //在后台处理资源文件回收。
};
