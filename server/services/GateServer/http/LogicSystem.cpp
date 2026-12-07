#include "http/LogicSystem.h"

#include "auth/MysqlDao.h"
#include "auth/PasswordPool.h"
#include "cache/CacheKeys.h"
#include "cache/RedisMgr.h"
#include "http/HttpConnection.h"
#include "logging/Log.h"
#include "protocol/JsonUtil.h"
#include "protocol/Protocol.h"
#include "rpc/StatusGrpcClient.h"
#include "rpc/VerifyGrpcClient.h"

#include <boost/asio/post.hpp>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <functional>
#include <memory>
#include <spdlog/spdlog.h>
#include <string>
#include <utility>
#include <vector>

//按路由校验参数、限制认证请求和调用下游服务。长耗时的密码任务不会占据 HTTP 事件循环。

namespace {
constexpr int kCodeCooldownSeconds = 60;
constexpr int kCodeRateWindowSeconds = 3600;
constexpr int kCodeEmailHourlyLimit = 5;
constexpr int kCodeIpHourlyLimit = 20;
constexpr char kCodeCooldownPrefix[] = "code_cd_";
constexpr char kLoginFailPrefix[] = "loginfail_";
constexpr char kLoginFailIpPrefix[] = "loginfail_ip_";
constexpr int kLoginFailWindowSeconds = 60;
constexpr int kLoginAccountFailLimit = 5;
constexpr int kLoginIpFailLimit = 20;
constexpr int kLoginIpAttemptLimit = 120; //每分钟，先拦住并发请求再分配口令线程。
constexpr char kCodeEmailRatePrefix[] = "code_hr_";
constexpr char kCodeIpRatePrefix[] = "code_ip_";

//日志里不留完整邮箱：保留首字符与域名，能定位账号又不会把通讯录写进日志
std::string MaskEmail(const std::string& email)
{
	const auto at = email.find('@'); //日志仅保留脱敏后的地址，业务请求仍使用完整邮箱。
	if (at == std::string::npos || at == 0)
		return "***";
	return email.substr(0, 1) + "***" + email.substr(at);
}

//进程启动时刻，健康检查用来回报运行时长
std::chrono::steady_clock::time_point ProcessStartTime()
{
	static const auto start = std::chrono::steady_clock::now(); //准备start，下面的处理使用这个值。
	return start;
}

//取客户端地址做 IP 维度限流；取不到时返回空串，调用方跳过该维度
std::string ClientIp(const std::shared_ptr<HttpConnection>& connection)
{
	boost::system::error_code ec;
	auto endpoint = connection->GetSocket().remote_endpoint(ec);
	if (ec)
		return {};
	return endpoint.address().to_string();
}

//邮箱在数据库里按不区分大小写比较，在 Redis 里却区分：
//入口统一 trim + 小写，验证码、注册、登录、重置才能落到同一个键上
std::string NormalizeEmail(const std::string& input)
{
	std::string email = input;
	const auto begin = email.find_first_not_of(" \t\r\n");
	const auto end = email.find_last_not_of(" \t\r\n");
	email = begin == std::string::npos ? "" : email.substr(begin, end - begin + 1);
	for (char& ch : email)
		ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	return email;
}

bool IsValidEmail(const std::string& email)
{
	if (email.size() < 5 || email.size() > 254)
		return false;
	const auto at = email.find('@');
	if (at == std::string::npos || at == 0 || at + 1 >= email.size())
		return false;
	if (email.find('@', at + 1) != std::string::npos)
		return false;
	if (at > 64)
		return false;
	const std::string domain = email.substr(at + 1);
	if (domain.front() == '.' || domain.back() == '.' || domain.find('.') == std::string::npos)
		return false;
	for (unsigned char ch : email) {
		if (ch <= 0x20 || ch == 0x7f)
			return false;
	}
	return true;
}

//用户名按字符数限制 2~20；拒绝空白、控制字符与路径/协议分隔符，
//中文与 emoji 按 UTF-8 首字节计数，不把一个汉字算成三字节
bool IsValidUserName(const std::string& name)
{
	std::size_t chars = 0;
	for (unsigned char ch : name) {
		if ((ch & 0xC0) == 0x80)
			continue;
		++chars;
		if (ch <= 0x20 || ch == 0x7f)
			return false;
		if (ch < 0x80 &&
		    std::string("@/\\:*?\"<>|").find(static_cast<char>(ch)) != std::string::npos)
			return false;
	}
	return chars >= 2 && chars <= 20;
}

//客户端发送的是 xor 变形后的口令，长度与原文一致。
//这里只校验长度与非空：具体字符集由客户端约束，服务端不做可逆解析
bool IsValidPasswordPayload(const std::string& pwd)
{
	//先限制密码字段的形状和长度，再把它交给高开销的哈希任务。
	return pwd.size() >= 6 && pwd.size() <= 15 && pwd.find('\0') == std::string::npos;
}

//把"哈希 + 落库"放到口令线程池执行：Argon2id 单次 64 MiB，
//在单线程 io_context 上做会把所有 HTTP 请求一起卡住。
//work 在池线程算完得到回包，再回投到连接所属的 IO 线程写响应；
//队列排满时立刻回可重试错误，不让请求等到超时
void PostGatewayWork(const std::shared_ptr<HttpConnection>& connection,
    std::function<Json::Value()> work, PasswordPool& pool = PasswordPool::Instance())
{
	connection->DeferResponse();
	const bool queued = pool.Post([connection, work = std::move(work)]() {
		Json::Value response;
		try {
			response = work();
		} catch (const std::exception& e) {
			//任务异常也要回包，否则连接只能等到 15 秒截止时间才被关闭
			Log::Error() << "password work failed: " << e.what();
			response["error"] = ErrorCodes::RPCFailed;
		}
		//投递给所属事件循环，调用线程无需等待执行。
		boost::asio::post(connection->GetSocket().get_executor(),
		    [connection, response]() { connection->SendDeferred(JsonToCompact(response)); });
	});
	if (queued)
		return;

	Json::Value busy;
	busy["error"] = ErrorCodes::ServiceUnavailable;
	connection->SendDeferred(JsonToCompact(busy));
}

//所有同步入口共用的写回包：统一 content-type 与紧凑 JSON
void WriteJson(const std::shared_ptr<HttpConnection>& connection, const Json::Value& response)
{
	//把业务结果显式写成 JSON 响应，HTTP 状态由传入分支决定。
	connection->SetJsonResponse(JsonToCompact(response));
}

void Fail(const std::shared_ptr<HttpConnection>& connection, int error)
{
	Json::Value response;
	response["error"] = error;
	WriteJson(connection, response);
}

//解析请求体并检查必填字段的类型：所有字段在协议里都是字符串。
//失败时由调用方回 Error_Json，不在这里写响应，避免异步分支重复发送
bool ReadJson(const std::shared_ptr<HttpConnection>& connection, Json::Value& root,
    std::initializer_list<const char*> required)
{
	//从 HTTP 请求正文解析 JSON，并在这里验明它是对象。
	if (!JsonFromString(connection->RequestBody(), root) || !root.isObject())
		return false;
	for (const char* key : required) {
		if (!root[key].isString())
			return false;
	}
	return true;
}

//登录限流键统一小写：MySQL 的邮箱比较不区分大小写，Redis 键区分，
//不归一化的话换个大小写就能绕过同一账号的失败计数
std::string ToLowerAscii(std::string text)
{
	for (char& ch : text)
		ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	return text;
}

long long ReadCounter(const std::string& key)
{
	std::string value; //读出当前限流键中的计数，无值时走默认值。
	if (!RedisMgr::GetInstance()->Get(key, value))
		return 0;
	return std::strtoll(value.c_str(), nullptr, 10);
}

int CheckVerification(const std::string& email, const std::string& entered, bool consume)
{
	auto* reply = RedisMgr::GetInstance()->Eval(R"lua(
local code = redis.call('GET', KEYS[1])
if not code then return 1003 end
if code == ARGV[1] then
  if ARGV[2] == '1' then redis.call('DEL', KEYS[1], KEYS[2]) end
  return 0
end
local ttl = redis.call('PTTL', KEYS[1])
local attempts = redis.call('INCR', KEYS[2])
if attempts == 1 then redis.call('PEXPIRE', KEYS[2], math.max(ttl, 1)) end
if attempts >= 5 then
  redis.call('DEL', KEYS[1], KEYS[2])
  return 1105
end
return 1004
)lua",
	    {VerifyCodeKey(email), "verify_attempt_" + email}, {entered, consume ? "1" : "0"});
	const int error = reply && reply->type == REDIS_REPLY_INTEGER ? static_cast<int>(reply->integer)
	                                                              : ErrorCodes::ServiceUnavailable;
	freeReplyObject(reply);
	return error;
}

bool RevokeAccountAccess(int uid, const std::string& token = {}, const std::string& name = {})
{
	auto* reply = RedisMgr::GetInstance()->Eval(R"lua(
if ARGV[1] ~= '' and redis.call('GET', KEYS[1]) ~= ARGV[1] then return 0 end
local sid = redis.call('HGET', KEYS[2], 'sid')
if sid then redis.call('SET', KEYS[3], sid, 'EX', 180) end
local t = redis.call('TIME')
local now = tonumber(t[1]) * 1000 + math.floor(tonumber(t[2]) / 1000)
local epoch = math.max(now, tonumber(redis.call('GET', KEYS[4]) or '0') + 1)
redis.call('SET', KEYS[4], epoch, 'EX', 86400)
redis.call('DEL', KEYS[1])
if #KEYS == 6 then redis.call('DEL', KEYS[5], KEYS[6]) end
return 1
)lua",
	    name.empty()
	        ? std::vector<std::string>{UserTokenKey(uid), UserLeaseKey(uid), RevokedSessionKey(uid),
	              UserEpochKey(uid)}
	        : std::vector<std::string>{UserTokenKey(uid), UserLeaseKey(uid), RevokedSessionKey(uid),
	              UserEpochKey(uid), "ubaseinfo_" + std::to_string(uid), "nameinfo_" + name},
	    {token});
	const bool revoked = reply && reply->type == REDIS_REPLY_INTEGER && reply->integer == 1;
	freeReplyObject(reply);
	return revoked;
}

} // namespace

LogicSystem::LogicSystem()
{
	//健康检查：部署脚本与容器探针用，任一依赖不可用就回 503，
	//响应体带上细分原因，排障时不用再登机器看日志
	RegGet("/healthz", [](std::shared_ptr<HttpConnection> connection) {
		const bool redis_ok = RedisMgr::GetInstance()->Ping();
		const bool mysql_ok = MysqlDao::GetInstance()->Ping();
		const bool healthy = redis_ok && mysql_ok;

		Json::Value root;
		root["status"] = healthy ? "ok" : "degraded";
		root["redis"] = redis_ok;
		root["mysql"] = mysql_ok;
		root["uptime_seconds"] =
		    static_cast<Json::Int64>(std::chrono::duration_cast<std::chrono::seconds>(
		        std::chrono::steady_clock::now() - ProcessStartTime())
		            .count());

		connection->_response.set(http::field::content_type, "application/json");
		connection->SetResult(healthy ? http::status::ok : http::status::service_unavailable);
		beast::ostream(connection->_response.body()) << JsonToCompact(root);
		return true;
	});

	RegPost("/get_verifycode", [](std::shared_ptr<HttpConnection> connection) {
		Json::Value root;
		if (!ReadJson(connection, root, {"email"})) {
			Fail(connection, ErrorCodes::Error_Json);
			return true;
		}

		const std::string email = NormalizeEmail(root["email"].asString());
		if (!IsValidEmail(email)) {
			Fail(connection, ErrorCodes::Error_Json);
			return true;
		}

		//发送频控：先卡 60 秒冷却，再卡邮箱与 IP 的小时配额。
		//Redis 不可用时按 RPC 失败返回，不能把限流器变成放行器
		const long long hour_bucket = std::time(nullptr) / kCodeRateWindowSeconds;
		const int cooldown = RedisMgr::GetInstance()->SetNxEx(
		    kCodeCooldownPrefix + email, "1", kCodeCooldownSeconds);
		if (cooldown <= 0) {
			Json::Value response;
			response["error"] =
			    cooldown < 0 ? ErrorCodes::RPCFailed : ErrorCodes::VerifyTooFrequent;
			response["email"] = email;
			WriteJson(connection, response);
			return true;
		}

		int rate_error = 0;
		const long long email_count = RedisMgr::GetInstance()->IncrWithTtl(
		    kCodeEmailRatePrefix + email + "_" + std::to_string(hour_bucket),
		    kCodeRateWindowSeconds);
		if (email_count < 0)
			rate_error = ErrorCodes::RPCFailed;
		else if (email_count > kCodeEmailHourlyLimit)
			rate_error = ErrorCodes::VerifyTooFrequent;

		const std::string ip = ClientIp(connection);
		if (rate_error == 0 && !ip.empty()) {
			const long long ip_count = RedisMgr::GetInstance()->IncrWithTtl(
			    kCodeIpRatePrefix + ip + "_" + std::to_string(hour_bucket), kCodeRateWindowSeconds);
			if (ip_count < 0)
				rate_error = ErrorCodes::RPCFailed;
			else if (ip_count > kCodeIpHourlyLimit)
				rate_error = ErrorCodes::VerifyTooFrequent;
		}
		if (rate_error != 0) {
			Json::Value response;
			response["error"] = rate_error;
			response["email"] = email;
			WriteJson(connection, response);
			return true;
		}

		PostGatewayWork(
		    connection,
		    [email] {
			    const auto reply = VerifyGrpcClient::GetInstance()->GetVerifyCode(email);
			    Json::Value response;
			    response["error"] = reply.error();
			    response["email"] = email;
			    return response;
		    },
		    PasswordPool::Mail());
		return true;
	});

	RegPost("/user_register", [](std::shared_ptr<HttpConnection> connection) {
		Json::Value root;
		if (!ReadJson(connection, root, {"email", "user", "passwd", "confirm", "verifycode"})) {
			Fail(connection, ErrorCodes::Error_Json);
			return true;
		}

		const std::string email = NormalizeEmail(root["email"].asString());
		const std::string name = root["user"].asString();
		const std::string pwd = root["passwd"].asString();
		if (!IsValidEmail(email) || !IsValidUserName(name) || !IsValidPasswordPayload(pwd)) {
			Fail(connection, ErrorCodes::Error_Json);
			return true;
		}
		if (pwd != root["confirm"].asString()) {
			Fail(connection, ErrorCodes::PasswdErr);
			return true;
		}

		//注册要写库并生成哈希，同样交给口令线程池
		PostGatewayWork(connection, [name, email, pwd, entered = root["verifycode"].asString()] {
			Json::Value result;
			const int verified = CheckVerification(email, entered, true);
			if (verified != ErrorCodes::Success) {
				result["error"] = verified;
				return result;
			}
			const int uid = MysqlDao::GetInstance()->RegUser(name, email, pwd);
			if (uid == 0 || uid == -1) {
				Log::Warn() << " account already exists: " << MaskEmail(email);
				result["error"] = ErrorCodes::UserExist;
				return result;
			}

			spdlog::info("register ok uid={} account={} name={}", uid, MaskEmail(email), name);
			result["error"] = 0;
			result["uid"] = uid;
			result["email"] = email;
			result["user"] = name;
			return result;
		});
		return true;
	});

	RegPost("/reset_pwd", [](std::shared_ptr<HttpConnection> connection) {
		Json::Value root;
		if (!ReadJson(connection, root, {"email", "user", "passwd", "verifycode"})) {
			Fail(connection, ErrorCodes::Error_Json);
			return true;
		}

		const std::string email = NormalizeEmail(root["email"].asString());
		const std::string name = root["user"].asString();
		const std::string pwd = root["passwd"].asString();
		if (!IsValidEmail(email) || name.empty() || !IsValidPasswordPayload(pwd)) {
			Fail(connection, ErrorCodes::Error_Json);
			return true;
		}

		PostGatewayWork(connection, [name, email, pwd, entered = root["verifycode"].asString()] {
			Json::Value result;
			const int verified = CheckVerification(email, entered, false);
			if (verified != ErrorCodes::Success) {
				result["error"] = verified;
				return result;
			}
			int uid = 0;
			const auto updated =
			    MysqlDao::GetInstance()->ResetPassword(name, email, pwd, uid, [&](int user) {
				    const int verified = CheckVerification(email, entered, true);
				    if (verified != ErrorCodes::Success)
					    return verified;
				    return RevokeAccountAccess(user) ? int(ErrorCodes::Success)
				                                     : int(ErrorCodes::ServiceUnavailable);
			    });
			result["error"] = updated;
			if (updated != ErrorCodes::Success)
				return result;
			StatusGrpcClient::GetInstance()->DisconnectRevokedSession(uid, 2);
			spdlog::info("password reset ok account={} name={} token revoked uid={}",
			    MaskEmail(email), name, uid);
			result["error"] = 0;
			result["email"] = email;
			result["user"] = name;
			return result;
		});
		return true;
	});

	RegPost("/resume_chat", [](std::shared_ptr<HttpConnection> connection) {
		Json::Value root;
		if (!ReadJson(connection, root, {"token"}) || !root["uid"].isInt() ||
		    root["uid"].asInt() <= 0 || root["token"].asString().empty()) {
			Fail(connection, ErrorCodes::Error_Json);
			return true;
		}
		PostGatewayWork(connection, [uid = root["uid"].asInt(), token = root["token"].asString()] {
			const auto route = StatusGrpcClient::GetInstance()->GetChatServer(uid, token);
			Json::Value result;
			result["error"] = route.error();
			if (route.error() == ErrorCodes::Success) {
				result["uid"] = uid;
				result["host"] = route.host();
				result["port"] = route.port();
				result["res_host"] = route.res_host();
				result["res_port"] = route.res_port();
			}
			return result;
		});
		return true;
	});

	RegPost("/close_account", [](std::shared_ptr<HttpConnection> connection) {
		Json::Value root;
		if (!ReadJson(connection, root, {"token", "passwd"}) || !root["uid"].isInt() ||
		    !root["token"].isString() || !root["passwd"].isString() || root["uid"].asInt() <= 0 ||
		    !IsValidPasswordPayload(root["passwd"].asString())) {
			Fail(connection, ErrorCodes::Error_Json);
			return true;
		}
		const int uid = root["uid"].asInt();
		PostGatewayWork(
		    connection, [uid, token = root["token"].asString(), pwd = root["passwd"].asString()] {
			    Json::Value response;
			    auto redis = RedisMgr::GetInstance();
			    const std::string token_key = UserTokenKey(uid);
			    std::string stored;
			    if (token.empty() || !redis->Get(token_key, stored) || token != stored) {
				    response["error"] = ErrorCodes::TokenInvalid;
				    return response;
			    }
			    const std::string failures = "close_account_attempt_" + std::to_string(uid);
			    const auto attempts = redis->IncrWithTtl(failures, 300);
			    if (attempts < 0 || attempts > 5) {
				    response["error"] =
				        attempts < 0 ? ErrorCodes::ServiceUnavailable : ErrorCodes::TooManyRequests;
				    return response;
			    }

			    std::vector<std::pair<long long, std::string>> groups;
			    const int result = MysqlDao::GetInstance()->CloseAccount(uid, pwd, groups,
			        [&](const std::string& name) { return RevokeAccountAccess(uid, token, name); });
			    response["error"] = result;
			    response["uid"] = uid;
			    if (result == ErrorCodes::Success) {
				    StatusGrpcClient::GetInstance()->DisconnectRevokedSession(uid, 4);
			    } else if (result == ErrorCodes::OwnsActiveGroups) {
				    response["groups"] = Json::arrayValue;
				    for (const auto& [id, name] : groups) {
					    Json::Value group;
					    group["thread_id"] = Json::Int64(id);
					    group["name"] = name;
					    response["groups"].append(group);
				    }
			    }
			    return response;
		    });
		return true;
	});

	RegPost("/user_login", [](std::shared_ptr<HttpConnection> connection) {
		Json::Value root;
		if (!ReadJson(connection, root, {"email", "passwd"})) {
			Fail(connection, ErrorCodes::Error_Json);
			return true;
		}

		const std::string email = NormalizeEmail(root["email"].asString());
		const std::string pwd = root["passwd"].asString();
		if (!IsValidEmail(email) || !IsValidPasswordPayload(pwd)) {
			Fail(connection, ErrorCodes::PasswdInvalid);
			return true;
		}

		//先查失败次数，过限的登录请求直接返回，避免占用哈希线程。
		//只统计失败、成功清零，正常用户偶发输错不会被长期锁住
		const std::string account = ToLowerAscii(email);
		const long long bucket = std::time(nullptr) / kLoginFailWindowSeconds;
		const std::string account_key = kLoginFailPrefix + account + "_" + std::to_string(bucket);
		const std::string ip = ClientIp(connection);
		const std::string ip_key =
		    ip.empty() ? std::string() : kLoginFailIpPrefix + ip + "_" + std::to_string(bucket);
		if (!ip.empty()) {
			const auto attempts = RedisMgr::GetInstance()->IncrWithTtl(
			    "login_attempt_ip_" + ip + "_" + std::to_string(bucket), kLoginFailWindowSeconds);
			if (attempts < 0 || attempts > kLoginIpAttemptLimit) {
				Fail(connection,
				    attempts < 0 ? ErrorCodes::ServiceUnavailable : ErrorCodes::TooManyRequests);
				return true;
			}
		}
		const long long account_fails = ReadCounter(account_key);
		const long long ip_fails = ip_key.empty() ? 0 : ReadCounter(ip_key);
		if (account_fails >= kLoginAccountFailLimit || ip_fails >= kLoginIpFailLimit) {
			Fail(connection, ErrorCodes::TooManyRequests);
			return true;
		}

		//剩下的活都绕不开密码校验：交给口令线程池，IO 线程继续接别的连接
		PostGatewayWork(connection, [email, pwd, account_key, ip_key]() {
			Json::Value result;
			UserInfo user_info;
			bool db_error = false;
			const bool pwd_valid =
			    MysqlDao::GetInstance()->CheckPwd(email, pwd, user_info, db_error);
			if (!pwd_valid) {
				//数据库不可用是服务端故障，不能当成密码错误，也不能累加失败次数
				if (db_error) {
					result["error"] = ErrorCodes::RPCFailed;
					return result;
				}
				RedisMgr::GetInstance()->IncrWithTtl(account_key, kLoginFailWindowSeconds);
				if (!ip_key.empty())
					RedisMgr::GetInstance()->IncrWithTtl(ip_key, kLoginFailWindowSeconds);
				spdlog::warn("login rejected account={} reason=bad_password", MaskEmail(email));
				result["error"] = ErrorCodes::PasswdInvalid;
				return result;
			}

			RedisMgr::GetInstance()->Del(account_key);
			if (!ip_key.empty())
				RedisMgr::GetInstance()->Del(ip_key);

			message::GetChatServerRsp reply;
			const bool current = MysqlDao::GetInstance()->WithCurrentCredential(user_info,
			    [&] { reply = StatusGrpcClient::GetInstance()->GetChatServer(user_info.uid); });
			if (!current || reply.error()) {
				if (current && reply.error() == ErrorCodes::AccountSuspended) {
					result["error"] = ErrorCodes::AccountSuspended;
					return result;
				}
				Log::Error() << "grpc get chat server failed, error is " << reply.error();
				result["error"] = ErrorCodes::RPCFailed;
				return result;
			}

			spdlog::info("login ok uid={} account={} chat={}:{}", user_info.uid, MaskEmail(email),
			    reply.host(), reply.port());
			result["error"] = 0;
			result["email"] = email;
			result["uid"] = user_info.uid;
			result["token"] = reply.token();
			result["host"] = reply.host();
			result["port"] = reply.port();
			result["res_host"] = reply.res_host();
			result["res_port"] = reply.res_port();
			return result;
		});
		return true;
	});
}

void LogicSystem::RegGet(std::string url, HttpHandler handler)
{
	_get_handlers.insert(make_pair(url, handler)); //将纯 URL 路径与 GET 处理器关联起来。
}

void LogicSystem::RegPost(std::string url, HttpHandler handler)
{
	_post_handlers.insert(make_pair(url, handler)); //将纯 URL 路径与 POST 处理器关联起来。
}

bool LogicSystem::HandleGet(std::string path, std::shared_ptr<HttpConnection> con)
{
	//如果没有找到对应URL的处理函数, 返回false, 让网络层返回404错误
	if (_get_handlers.find(path) == _get_handlers.end()) {
		return false;
	}
	_get_handlers[path](con);
	return true;
}

bool LogicSystem::HandlePost(std::string path, std::shared_ptr<HttpConnection> con)
{
	//只有注册过的 POST 路径会进入处理器，其余交给连接层回应未找到。
	if (_post_handlers.find(path) == _post_handlers.end()) {
		return false;
	}
	_post_handlers[path](con);
	return true;
}
