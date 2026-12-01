#pragma once
// 逻辑系统：按会话分派到多个 LogicWorker，并保存上传进度
//

#include "util/Singleton.h"
#include "transport/CSession.h"
#include "protocol/data.h"
#include "protocol/const.h"
#include <vector>
#include <memory>
#include <map>
#include <mutex>
#include <string>
#include <chrono>

class LogicWorker;

class LogicSystem : public Singleton<LogicSystem>
{
	friend class Singleton<LogicSystem>;
public:
	~LogicSystem();

	void PostMsgToQue(std::shared_ptr<LogicNode> msg); //按会话ID分派到一个LogicWorker
	void Stop(); //停止并回收所有逻辑线程

	void AddFileInfo(std::shared_ptr<FileInfo> info); //登记一次上传的进度
	long long ReservedUploadBytes(int uid, const std::string& except);
	std::shared_ptr<FileInfo> GetFileInfo(int uid, const std::string& md5); //只查内存
	//内存中没有时从Redis恢复，供暂停后换连接续传使用
	bool LoadFileInfo(int uid, const std::string& md5, std::shared_ptr<FileInfo>& info);
	void SaveFileInfo(const std::shared_ptr<FileInfo>& info); //写Redis并更新内存
	void RemoveFileInfo(const std::shared_ptr<FileInfo>& info);

private:
	LogicSystem();

	std::vector<std::shared_ptr<LogicWorker>> _workers; //固定数量，按会话哈希取
	std::map<std::string, std::shared_ptr<FileInfo>> _file_infos; //uid + md5 -> 进度
	std::mutex _file_mtx; //多个LogicWorker与FileWorker共同访问
	std::chrono::steady_clock::time_point _next_file_sweep{};
};
