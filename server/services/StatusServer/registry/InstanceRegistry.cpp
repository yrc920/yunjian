#include "registry/InstanceRegistry.h"

#include "cache/RedisMgr.h"
#include "config/ConfigMgr.h"
#include "logging/Log.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <map>
#include <sstream>
#include <string>
#include <vector>

//实例定期刷新 TTL 和负载。过期或正在排空的实例不会接收新的登录。

namespace {
constexpr int kInstanceTtlSeconds = 90;

//注册：保留已有的负载与 draining 状态，只覆盖地址与容量
//这样进程重启不会把运维设置的"下线中"抹掉，负载也不会瞬间归零后抢到大量新连接
const char* kRegisterScript = R"lua(
if redis.call('EXISTS', KEYS[1]) == 0 then
  redis.call('HSET', KEYS[1], 'draining', 0)
end
--注册意味着进程刚启动，负载从 0 重新开始；draining 保留，运维下线状态不能被重启抹掉
redis.call('HSET', KEYS[1], 'conns', 0, 'sessions', 0,
           'host', ARGV[1], 'rpc_host', ARGV[2], 'client_port', ARGV[3],
           'rpc_port', ARGV[4], 'capacity', ARGV[5], 'started_at', ARGV[6])
redis.call('PEXPIRE', KEYS[1], ARGV[7])
return 1
)lua";

//心跳：注册过期后返回 0，ChatServer 据此重新注册，而不是带着失效状态继续跑
const char* kHeartbeatScript = R"lua(
if redis.call('EXISTS', KEYS[1]) == 0 then return {0, 0} end
redis.call('HSET', KEYS[1], 'conns', ARGV[1], 'sessions', ARGV[2])
redis.call('PEXPIRE', KEYS[1], ARGV[3])
local draining = redis.call('HGET', KEYS[1], 'draining') or '0'
return {1, tonumber(draining)}
)lua";

const char* kDrainScript = R"lua(
if redis.call('EXISTS', KEYS[1]) == 0 then return 0 end
redis.call('HSET', KEYS[1], 'draining', 1)
redis.call('PEXPIRE', KEYS[1], ARGV[1])
return 1
)lua";

std::string InstanceKey(const std::string& name)
{
	return "inst_" + name; //每个已注册聊天实例有一个独立 Redis 键。
}

int ParseInt(const std::map<std::string, std::string>& fields, const std::string& key, int fallback)
{
	auto iter = fields.find(key); //把 Redis 中存成文本的负载或端口字段还原成整数。
	if (iter == fields.end() || iter->second.empty())
		return fallback;
	char* end = nullptr;
	const long value = std::strtol(iter->second.c_str(), &end, 10);
	if (end == iter->second.c_str())
		return fallback;
	return static_cast<int>(value);
}

} // namespace

InstanceRegistry::InstanceRegistry()
{
	//配置里的实例名是唯一允许注册的白名单，防止任意进程把自己登记成聊天实例
	auto& cfg = ConfigMgr::Inst();
	std::stringstream stream(cfg["chatservers"]["Name"]);
	std::string word;
	while (std::getline(stream, word, ',')) {
		if (!word.empty())
			_allowed.push_back(word);
	}
	if (_allowed.empty())
		Log::Error() << "[instance] 请在 [chatservers] Name 中配置聊天实例";
}

InstanceRegistry& InstanceRegistry::Inst()
{
	static InstanceRegistry registry; //状态服务共享的实例注册入口。
	return registry;
}

bool InstanceRegistry::Allowed(const std::string& name) const
{
	//实例名必须出现在配置的实例列表里。
	return std::find(_allowed.begin(), _allowed.end(), name) != _allowed.end();
}

bool InstanceRegistry::Register(const std::string& name, const std::string& host,
    const std::string& rpc_host, int client_port, int rpc_port, int capacity,
    int& heartbeat_seconds, bool& draining)
{
	heartbeat_seconds = kInstanceHeartbeatSeconds;
	draining = false;
	if (name.empty() || host.empty() || client_port <= 0 || rpc_port <= 0)
		return false;
	//容器部署时客户端地址与控制面地址不同，未单独配置就退回客户端地址
	const std::string control_host = rpc_host.empty() ? host : rpc_host;

	if (!Allowed(name)) {
		Log::Warn() << "[instance] register rejected name=" << name << " not in whitelist";
		return false;
	}

	//容量缺省或非法时按 1000 处理，避免除零与"容量 0 永远排在最后"
	if (capacity <= 0)
		capacity = 1000;

	const std::vector<std::string> keys{InstanceKey(name)};
	const std::vector<std::string> args{host, control_host, std::to_string(client_port),
	    std::to_string(rpc_port), std::to_string(capacity), std::to_string(std::time(nullptr)),
	    std::to_string(kInstanceTtlSeconds * 1000)};

	auto* reply = RedisMgr::GetInstance()->Eval(kRegisterScript, keys, args);
	const bool ok = reply && reply->type == REDIS_REPLY_INTEGER && reply->integer == 1;
	freeReplyObject(reply);
	if (ok) {
		InstanceInfo info;
		if (Get(name, info))
			draining = info.draining;
		Log::Info() << "[instance] registered name=" << name << " " << host << ":" << client_port
		            << " rpc=" << rpc_port;
	}
	return ok;
}

bool InstanceRegistry::Unregister(const std::string& name)
{
	if (name.empty())
		return false;
	const bool removed = RedisMgr::GetInstance()->Del(InstanceKey(name));
	Log::Info() << "[instance] unregistered name=" << name;
	return removed;
}

bool InstanceRegistry::Heartbeat(const std::string& name, int conns, int sessions, bool& draining)
{
	draining = false;
	if (name.empty())
		return false;

	const std::vector<std::string> keys{InstanceKey(name)};
	const std::vector<std::string> args{std::to_string(std::max(conns, 0)),
	    std::to_string(std::max(sessions, 0)), std::to_string(kInstanceTtlSeconds * 1000)};

	auto* reply = RedisMgr::GetInstance()->Eval(kHeartbeatScript, keys, args);
	if (!reply || reply->type != REDIS_REPLY_ARRAY || reply->elements < 2) {
		freeReplyObject(reply);
		return false;
	}
	const bool exists = reply->element[0]->integer == 1;
	draining = reply->element[1]->integer == 1;
	freeReplyObject(reply);
	return exists;
}

bool InstanceRegistry::Drain(const std::string& name, int grace_seconds)
{
	if (name.empty())
		return false;
	//宽限期至少保留一个注册周期，避免实例还没收到通知就被清掉
	const int ttl = std::max(grace_seconds, kInstanceTtlSeconds);
	auto* reply = RedisMgr::GetInstance()->Eval(
	    kDrainScript, {InstanceKey(name)}, {std::to_string(ttl * 1000)});
	const bool ok = reply && reply->type == REDIS_REPLY_INTEGER && reply->integer == 1;
	freeReplyObject(reply);
	Log::Info() << "[instance] drain name=" << name << " grace=" << ttl << "s";
	return ok;
}

bool InstanceRegistry::Get(const std::string& name, InstanceInfo& info)
{
	std::map<std::string, std::string> fields;
	if (!RedisMgr::GetInstance()->HGetAll(InstanceKey(name), fields) || fields.empty())
		return false;

	auto host = fields.find("host");
	if (host == fields.end() || host->second.empty())
		return false;

	info.name = name;
	info.host = host->second;
	auto rpc_host = fields.find("rpc_host");
	info.rpc_host =
	    (rpc_host != fields.end() && !rpc_host->second.empty()) ? rpc_host->second : info.host;
	info.client_port = ParseInt(fields, "client_port", 0);
	info.rpc_port = ParseInt(fields, "rpc_port", 0);
	info.capacity = ParseInt(fields, "capacity", 1000);
	info.conns = ParseInt(fields, "conns", 0);
	info.sessions = ParseInt(fields, "sessions", 0);
	info.draining = ParseInt(fields, "draining", 0) == 1;
	info.started_at = ParseInt(fields, "started_at", 0);
	return info.client_port > 0 && info.rpc_port > 0;
}

std::vector<InstanceInfo> InstanceRegistry::List()
{
	std::vector<InstanceInfo> result;
	for (const auto& name : _allowed) {
		InstanceInfo info;
		if (Get(name, info))
			result.push_back(info); //追加到响应。
	}
	return result;
}

bool InstanceRegistry::Pick(InstanceInfo& info)
{
	const auto instances = List();
	bool found = false;
	for (const auto& candidate : instances) {
		if (candidate.draining || candidate.host.empty() || candidate.client_port <= 0 ||
		    candidate.rpc_port <= 0)
			continue;
		if (!found) {
			info = candidate;
			found = true;
			continue;
		}
		//按 sessions/capacity 比较，用交叉相乘避免浮点误差
		const long long lhs =
		    static_cast<long long>(candidate.sessions) * std::max(info.capacity, 1);
		const long long rhs =
		    static_cast<long long>(info.sessions) * std::max(candidate.capacity, 1);
		if (lhs < rhs || (lhs == rhs && candidate.name < info.name)) {
			info = candidate;
		}
	}
	return found;
}
