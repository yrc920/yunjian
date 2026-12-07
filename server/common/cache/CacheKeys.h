#pragma once

#include <string>

//登录令牌有效期：每次成功登录（含自动登录）按当前时间续期，
//连续一周没登录才失效，避免"用着用着突然要重新输密码"。
inline constexpr int kTokenTtlSeconds = 7 * 24 * 3600;

//访问令牌在 Redis 里的键：StatusServer 签发、ChatServer 校验、网关在重置密码时吊销，
//三处必须用同一种拼法
//注销或改密时暂存被撤销的会话，供状态服务发断开通知。
inline std::string RevokedSessionKey(int uid)
{
	//与状态服务约定同一键名，注销后可以定位被撤销的会话。
	return "revoked_session_" + std::to_string(uid);
}

//读取账号的所在实例与当前会话标识。
inline std::string UserLeaseKey(int uid)
{
	return "sess_" + std::to_string(uid); //在线路由按用户编号索引。
}

//保存该账号租约的单调序号，用来区分新旧连接。
inline std::string UserEpochKey(int uid)
{
	return "epoch_" + std::to_string(uid); //同一用户的租约代数独立于在线地址保存。
}

//网关发给账号的登录令牌由各服务通过这个键校验。
inline std::string UserTokenKey(int uid)
{
	return "utoken_" + std::to_string(uid); //按 UID 找到网关下发的认证令牌。
}

//运维核实事件后写入带期限的停用记录。各服务只读取存在状态，工单号留在运维侧。
inline std::string AccountSuspensionKey(int uid)
{
	return "account_suspended_" + std::to_string(uid);
}

//发码和验证码校验共用邮箱键。
inline std::string VerifyCodeKey(const std::string& email)
{
	return "code_" + email; //发码和校验必须由同一个邮箱计算出同一个键。
}

//按 UID 读取资料快照。
inline std::string UserProfileKey(int uid)
{
	return "ubaseinfo_" + std::to_string(uid); //账号公开资料的缓存索引与用户名索引分开维护。
}

//用户名查找的缓存索引，值是对应的资料快照。
inline std::string UserNameKey(const std::string& name)
{
	return "nameinfo_" + name; //搜索用户名时用这一方向的缓存键。
}
