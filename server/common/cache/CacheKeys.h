#pragma once

#include <string>

//登录令牌有效期：每次成功登录（含自动登录）按当前时间续期，
//连续一周没登录才失效，避免"用着用着突然要重新输密码"。
inline constexpr int kTokenTtlSeconds = 7 * 24 * 3600;

//访问令牌在 Redis 里的键：StatusServer 签发、ChatServer 校验、网关在重置密码时吊销，
//三处必须用同一种拼法
inline std::string RevokedSessionKey(int uid)
{
	return "revoked_session_" + std::to_string(uid);
}

inline std::string UserLeaseKey(int uid)
{
	return "sess_" + std::to_string(uid);
}

inline std::string UserEpochKey(int uid)
{
	return "epoch_" + std::to_string(uid);
}

inline std::string UserTokenKey(int uid)
{
	return "utoken_" + std::to_string(uid);
}

inline std::string VerifyCodeKey(const std::string& email)
{
	return "code_" + email;
}

inline std::string UserProfileKey(int uid)
{
	return "ubaseinfo_" + std::to_string(uid);
}

inline std::string UserNameKey(const std::string& name)
{
	return "nameinfo_" + name;
}
