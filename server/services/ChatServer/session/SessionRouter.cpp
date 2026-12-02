#include "session/SessionRouter.h"

#include "logging/Log.h"
#include "protocol/Protocol.h"
#include "rpc/StatusGrpcClient.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <vector>

//路由缓存只减少重复查找，最终在线位置由状态服务和租约决定。

namespace {
constexpr int kRouteCacheSeconds = 30;
constexpr int kRouteSingleNegativeSeconds = 1;
constexpr int kRouteCacheMax = 20000;

std::chrono::steady_clock::time_point ExpiryFor(bool online, int negative_seconds)
{
	//准备seconds，下面的处理使用这个值。
	const int seconds = online ? kRouteCacheSeconds : negative_seconds;
	return std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
}

} // namespace

SessionRouter& SessionRouter::Inst()
{
	static SessionRouter router; //进程内共用同一个在线路由缓存。
	return router;
}

void SessionRouter::Store(int uid, bool online, const std::string& instance, int negative_seconds)
{
	if (uid <= 0)
		return;

	std::lock_guard<std::mutex> guard(_mutex);
	CacheEntry entry;
	entry.online = online;
	entry.instance = instance;
	entry.expires = ExpiryFor(online, negative_seconds);
	_cache[uid] = entry;
	TrimIfNeeded();
}

void SessionRouter::TrimIfNeeded()
{
	//只在超过上限时清理：先删过期项，仍然过多就丢弃最早写入的一批
	if (_cache.size() <= static_cast<size_t>(kRouteCacheMax))
		return;

	const auto now = std::chrono::steady_clock::now();
	for (auto iter = _cache.begin(); iter != _cache.end();) {
		if (iter->second.expires <= now)
			iter = _cache.erase(iter);
		else
			++iter;
	}
	while (_cache.size() > static_cast<size_t>(kRouteCacheMax))
		_cache.erase(_cache.begin()); //移除本机文件路径。
}

void SessionRouter::Invalidate(int uid)
{
	std::lock_guard<std::mutex> guard(_mutex);
	_cache.erase(uid); //移除本机文件路径。
}

bool SessionRouter::Lookup(int uid, std::string& instance)
{
	instance.clear(); //清空实例名。
	if (uid <= 0)
		return false;

	{
		std::lock_guard<std::mutex> guard(_mutex);
		auto iter = _cache.find(uid);
		if (iter != _cache.end() && iter->second.expires > std::chrono::steady_clock::now()) {
			if (!iter->second.online)
				return false;
			instance = iter->second.instance;
			return !instance.empty();
		}
	}

	auto reply = StatusGrpcClient::GetInstance()->LookupRoute(uid);
	if (reply.error() != ErrorCodes::Success) {
		//查询失败时不写缓存，下一次必须重新问，不能把"查不到"当成"离线"
		return false;
	}

	if (reply.online() && !reply.instance().empty()) {
		Store(uid, true, reply.instance());
		instance = reply.instance();
		return true;
	}

	//单点查询用更短的负缓存：登录后的第一条私聊不会被 5 秒窗口挡掉
	Store(uid, false, "", kRouteSingleNegativeSeconds);
	return false;
}

std::map<int, std::string> SessionRouter::LookupBatch(const std::vector<int>& uids)
{
	std::map<int, std::string> result;
	if (uids.empty())
		return result;

	std::vector<int> misses;
	misses.reserve(uids.size());
	{
		std::lock_guard<std::mutex> guard(_mutex);
		const auto now = std::chrono::steady_clock::now();
		for (int uid : uids) {
			if (uid <= 0)
				continue;
			auto iter = _cache.find(uid);
			if (iter == _cache.end() || iter->second.expires <= now) {
				misses.push_back(uid);
				continue;
			}
			if (iter->second.online)
				result[uid] = iter->second.instance;
		}
	}

	//未命中的按批回源，一次最多 200 个，避免单个请求体过大
	for (size_t offset = 0; offset < misses.size(); offset += 200) {
		const size_t end = std::min(misses.size(), offset + 200); //按下面的边界取值，避免读到范围之外。
		std::vector<int> chunk(misses.begin() + offset, misses.begin() + end);
		auto reply = StatusGrpcClient::GetInstance()->BatchLookupRoute(chunk);
		if (reply.error() != ErrorCodes::Success) {
			Log::Warn() << "[route] batch lookup failed size=" << chunk.size();
			continue;
		}

		for (const auto& entry : reply.entries()) {
			const bool online = entry.online() && !entry.instance().empty();
			Store(entry.uid(), online, entry.instance());
			if (online)
				result[entry.uid()] = entry.instance();
		}
	}
	return result;
}
