#include "transfer/LogicSystem.h"

#include "cache/RedisMgr.h"
#include "logging/Log.h"
#include "protocol/JsonUtil.h"
#include "protocol/Protocol.h"
#include "transfer/LogicWorker.h"

#include <algorithm>
#include <boost/filesystem.hpp>
#include <chrono>
#include <functional>
#include <json/json.h>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

//资源请求按连接分到固定逻辑线程。续传进度在内存和 Redis 中分别承担热路径与重连恢复。

namespace {
constexpr int kLogicWorkerCount = 4; //按会话分派的逻辑线程数
constexpr int kUploadProgressTtlSeconds = 3600; //续传进度保留一小时
}

LogicSystem::LogicSystem()
{
	//逻辑线程数固定：每个worker有自己的队列和线程，不与其他worker共享锁
	for (int i = 0; i < kLogicWorkerCount; ++i)
		_workers.push_back(std::make_shared<LogicWorker>()); //启动即建线程
}

LogicSystem::~LogicSystem()
{
	Stop(); //使基类析构时可以访问派生类的析构函数。
}

void LogicSystem::PostMessage(std::shared_ptr<LogicNode> msg)
{
	if (_workers.empty() || !msg || !msg->_session)
		return; //没有worker或消息不完整
	//同一会话固定同一线程
	auto index = std::hash<std::string>{}(msg->_session->GetSessionId()) % _workers.size();
	auto session = msg->_session;
	if (!_workers[index]->PostTask(std::move(msg)))
		session->Close();
}

void LogicSystem::Stop()
{
	for (auto& worker : _workers)
		worker->Stop(); //重复调用安全
}

namespace {
std::string UploadKey(int uid, const std::string& md5)
{
	return "file_upload_" + std::to_string(uid) + "_" + md5; //以所有者和摘要组成续传的唯一索引。
}
}

void LogicSystem::AddFileInfo(std::shared_ptr<FileInfo> info)
{
	if (!info)
		return;
	std::lock_guard<std::mutex> lock(_file_mtx); //多个逻辑线程与文件线程共用
	const auto now = std::chrono::steady_clock::now();
	if (now >= _next_file_sweep) {
		_next_file_sweep = now + std::chrono::minutes(1);
		std::erase_if(_file_infos, [now](const auto& entry) {
			return now - entry.second->_last_progress.load() >=
			       std::chrono::seconds(kUploadProgressTtlSeconds);
		});
	}
	_file_infos[UploadKey(info->_uid, info->_md5)] = std::move(info); //seq=1时覆盖旧记录
}

std::shared_ptr<FileInfo> LogicSystem::GetFileInfo(int uid, const std::string& md5)
{
	std::lock_guard<std::mutex> lock(_file_mtx);
	auto iter = _file_infos.find(UploadKey(uid, md5));
	if (iter == _file_infos.end())
		return nullptr; //内存里没有，调用方再走LoadFileInfo
	if (std::chrono::steady_clock::now() - iter->second->_last_progress.load() >=
	    std::chrono::seconds(kUploadProgressTtlSeconds)) {
		_file_infos.erase(iter);
		return nullptr;
	}
	return iter->second;
}

long long LogicSystem::ReservedUploadBytes(int uid, const std::string& except)
{
	std::lock_guard<std::mutex> lock(_file_mtx);
	const auto now = std::chrono::steady_clock::now();
	long long reserved = 0;
	for (const auto& [key, info] : _file_infos) {
		if (info->_uid == uid && info->_md5 != except &&
		    now - info->_last_progress.load() < std::chrono::seconds(kUploadProgressTtlSeconds))
			reserved += info->_remaining.load();
	}
	return reserved;
}

bool LogicSystem::LoadFileInfo(int uid, const std::string& md5, std::shared_ptr<FileInfo>& info)
{
	if (auto existing = GetFileInfo(uid, md5)) {
		info = std::move(existing);
		return true;
	}

	std::string value;
	if (!RedisMgr::GetInstance()->Get(UploadKey(uid, md5), value))
		return false; //Redis也没有这次传输

	Json::Value root;
	if (!JsonFromString(value, root) || !root.isObject())
		return false; //坏数据按没有进度处理

	auto loaded = std::make_shared<FileInfo>();
	loaded->_md5 = md5;
	loaded->_digest = root.get("digest", md5).asString(); //本地对象保存这次取得的文件摘要。
	loaded->_message_id = root.get("message_id", Json::Int64(0)).asInt64();
	loaded->_file_path = root["file_path"].asString(); //首次上传时确定的路径
	loaded->_name = root["name"].asString(); //文件名
	loaded->_uid = uid;
	loaded->_seq = root["seq"].asInt(); //最后落盘分片
	loaded->_accepted_seq = loaded->_seq; //从Redis恢复时只能从已落盘位置继续接收
	loaded->_total_size = root["total_size"].asInt64(); //总大小
	loaded->_trans_size = root["trans_size"].asInt64(); //已落盘大小
	loaded->_avatar = root["avatar"].asBool(); //是否头像

	//字段不完整说明 Redis 里是坏数据，按没有进度处理，客户端会从第一片重来
	if (loaded->_name.empty() || loaded->_file_path.empty())
		return false;

	//进度只在每 16 片或每 1 MB 落一次 Redis，服务重启后可能落后于磁盘。
	//续传必须以实际文件长度为准：按完整分片对齐，崩溃留下的半个分片截掉，
	//否则客户端从旧偏移继续追加会把重复字节写进文件
	boost::system::error_code ec;
	const auto bytes = boost::filesystem::file_size(loaded->_file_path, ec); //从文件系统获取实际大小。
	if (ec)
		return false; //Redis 有进度但磁盘没有文件，按全新上传处理（首片会截断重建）
	const long long complete_seq = static_cast<long long>(bytes) / wire::fileChunkBytes;
	const long long aligned = complete_seq * wire::fileChunkBytes;
	if (aligned != static_cast<long long>(bytes)) {
		boost::filesystem::resize_file(
		    loaded->_file_path, static_cast<std::uintmax_t>(aligned), ec); //丢弃不完整分片
		if (ec)
			return false;
	}
	if (aligned > loaded->_trans_size) {
		loaded->_trans_size = aligned;
		loaded->_seq = static_cast<int>(complete_seq);
		loaded->_accepted_seq = loaded->_seq;
	}

	loaded->_remaining.store(std::max(0LL, loaded->_total_size - loaded->_trans_size));
	std::lock_guard<std::mutex> lock(_file_mtx);
	info = _file_infos.try_emplace(UploadKey(uid, md5), std::move(loaded)).first->second;
	return true;
}

void LogicSystem::SaveFileInfo(const std::shared_ptr<FileInfo>& info)
{
	if (!info)
		return;

	Json::Value root;
	root["file_path"] = info->_file_path; //续传时沿用首次路径
	root["name"] = info->_name; //文件名
	root["digest"] = info->_digest;
	root["message_id"] = Json::Int64(info->_message_id);
	root["seq"] = info->_seq; //已落盘分片
	root["total_size"] = Json::Int64(info->_total_size); //总大小
	root["trans_size"] = Json::Int64(info->_trans_size); //已落盘大小
	root["avatar"] = info->_avatar; //是否头像

	if (!RedisMgr::GetInstance()->SetEx(UploadKey(info->_uid, info->_md5), JsonToCompact(root),
	        kUploadProgressTtlSeconds)) { //一小时过期
		Log::Warn() << "save file progress to redis failed, md5: " << info->_md5;
	}
}

void LogicSystem::RemoveFileInfo(const std::shared_ptr<FileInfo>& info)
{
	const auto key = UploadKey(info->_uid, info->_md5);
	std::lock_guard<std::mutex> lock(_file_mtx);
	const auto task = _file_infos.find(key);
	if (task == _file_infos.end() || task->second != info)
		return;
	RedisMgr::GetInstance()->Del(key);
	_file_infos.erase(task);
}
