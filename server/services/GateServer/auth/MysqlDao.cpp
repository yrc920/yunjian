#include "auth/MysqlDao.h"
#include "database/MysqlPool.h"
#include "config/ConfigMgr.h"
#include "auth/PasswordHash.h"
#include <cstdlib>
#include <chrono>
#include <iostream>
#include "logging/Log.h"

MysqlDao::MysqlDao()
{
	//连接参数从 [Mysql] 段读：Host/Port/User/Passwd/Schema，可选 QueryTimeoutMs/PoolSize
	pool_.reset(new MysqlPool(MysqlPoolOptionsFromConfig(8, "GateServer")));
}

MysqlDao::~MysqlDao() {
	pool_->Close(); //关闭连接池, 释放资源
}

int MysqlDao::RegUser(const std::string& name, const std::string& email, const std::string& pwd)
{
	//密码以哈希形式落库, 数据库中不出现明文。Argon2 是纯 CPU 计算（Release 约 40ms、
	//Debug 约 1s），放在借连接之前，不占着池连接算哈希
	const auto stored_pwd = PasswordHash::Hash(pwd);
	if (stored_pwd.empty())
		return -1;

	auto con = pool_->Acquire(); //从连接池中获取一个可用的MySQL会话对象
	if (!con)
		return -1; //池等待超时或已停止
	try {
		//name 与 email 都有唯一键：先查一次给出明确结果，并发由唯一键兜底
		auto exists = con->sql(
			"SELECT 1 FROM user WHERE name = ? OR email = ? LIMIT 1")
			.bind(name).bind(email).execute().fetchOne();
		if (!exists.isNull()) {
			return 0; //用户名或邮箱已存在
		}

		con->sql("INSERT INTO user (name, email, pwd) VALUES (?, ?, ?)")
			.bind(name).bind(email).bind(stored_pwd).execute();
		auto id_row = con->sql("SELECT LAST_INSERT_ID()").execute().fetchOne();
		if (id_row.isNull()) {
			return -1;
		}
		const int uid = id_row[0].get<int>();
		return uid;
	}
	catch (MysqlError& e) {
		//并发注册同一 name/email 时唯一键会拒绝，按"已存在"返回，不当成服务端故障
		const std::string message = e.what();
		if (message.find("Duplicate entry") != std::string::npos) {
			return 0;
		}
		LOG_ERROR << "mysql error: " << e.what();
		return -1;
	}
}

bool MysqlDao::Ping()
{
	auto con = pool_->Acquire();
	if (!con)
		return false; //池等待超时或已停止

	try {
		auto res = con->sql("SELECT 1").execute();
		auto row = res.fetchOne();
		return !row.isNull();
	}
	catch (MysqlError& e) {
		return false;
	}
}

bool MysqlDao::CheckEmail(const std::string& name, const std::string& email, bool& db_error) {
	db_error = false;
	auto con = pool_->Acquire();
	if (!con) {
		db_error = true;
		return false;
	}
	try {
		auto res = con->sql("SELECT email FROM user WHERE name = ? AND deleted_at IS NULL")
			.bind(name).execute();

		auto row = res.fetchOne();
		//用户名不存在时不能返回 true：否则 /reset_pwd 会给人"重置成功"的假象，
		//实际 UpdatePwd 影响 0 行。这里按"不匹配"处理，与邮箱错误同一个出口。
		if (row.isNull())
			return false;
		return email == row[0].get<std::string>();
	}
	catch (MysqlError& e) {
		db_error = true;
		LOG_ERROR << "mysql error: " << e.what();
		return false;
	}
}

//按用户名取 uid：重置密码成功后吊销访问令牌，账号不存在返回 0
int MysqlDao::GetUidByName(const std::string& name)
{
	auto con = pool_->Acquire();
	if (!con)
		return 0;
	try {
		auto row = con->sql("SELECT uid FROM user WHERE name = ? AND deleted_at IS NULL")
			.bind(name).execute().fetchOne();
		if (row.isNull())
			return 0;
		return row[0].get<int>();
	}
	catch (MysqlError& e) {
		LOG_ERROR << "mysql error loading uid by name: " << e.what();
		return 0;
	}
}

bool MysqlDao::UpdatePwd(const std::string& name, const std::string& newpwd) {
	//先算哈希再借连接：Argon2 单次几十毫秒，不能占着池连接做纯 CPU 计算
	const auto stored_pwd = PasswordHash::Hash(newpwd);
	if (stored_pwd.empty())
		return false;

	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		auto res = con->sql("UPDATE user SET pwd = ? WHERE name = ? AND deleted_at IS NULL")
			.bind(stored_pwd).bind(name).execute();

		//用户名不存在时 affected rows 为 0，不能把"没人被更新"报成成功
		return res.getAffectedItemsCount() > 0;
	}
	catch (MysqlError& e) {
		LOG_ERROR << "mysql error: " << e.what();
		return false;
	}
}

bool MysqlDao::CheckPwd(const std::string& email, const std::string& pwd, UserInfo& userInfo,
	bool& db_error) {
	db_error = false;

	//查询与校验分开：连接只包住取哈希的那一次往返，Argon2 在连接归还后执行。
	//否则一次登录会把池里的连接按住几十毫秒，并发登录时池很快被耗尽
	std::string stored_pwd;
	{
		auto con = pool_->Acquire();
		if (!con) {
			db_error = true;
			return false;
		}
		try {
			auto res = con->sql("SELECT uid, name, pwd FROM user WHERE email = ? AND deleted_at IS NULL")
				.bind(email).execute();

			auto row = res.fetchOne();
			//未查到该邮箱对应的用户, 按密码不匹配处理
			if (row.isNull())
				return false;

			userInfo.uid = row[0].get<int>();
			userInfo.name = row[1].get<std::string>();
			userInfo.email = email;
			stored_pwd = row[2].get<std::string>();
			userInfo.pwd = stored_pwd;
		}
		catch (MysqlError& e) {
			//查询本身失败（连接断开、SQL 错误）属于服务端故障
			db_error = true;
			LOG_ERROR << "mysql error: " << e.what();
			return false;
		}
	}

	const bool valid = PasswordHash::Verify(pwd, stored_pwd);
	if (!valid)
		return false;

	//旧账号仍可能是 256 MiB / 3 次的哈希：登录成功后顺手升级到当前参数。
	//升级是附加动作，拿不到连接或写失败都不影响本次登录
	if (PasswordHash::NeedsRehash(stored_pwd)) {
		const auto upgraded = PasswordHash::Hash(pwd);
		if (!upgraded.empty()) {
			auto con = pool_->Acquire();
			if (con) {
				try {
					con->sql("UPDATE user SET pwd = ? WHERE uid = ? AND deleted_at IS NULL AND pwd = ?")
						.bind(upgraded).bind(userInfo.uid).bind(stored_pwd).execute();
				}
				catch (MysqlError& e) {
					LOG_ERROR << "password rehash update failed: " << e.what();
				}
			}
		}
	}
	return true;
}

int MysqlDao::CloseAccount(int uid, const std::string& password,
	std::vector<std::pair<long long, std::string>>& owned_groups,
	const std::function<bool(const std::string&)>& revoke)
{
	std::string hash;
	try {
		{
			auto con = pool_->Acquire();
			if (!con)
				return ErrorCodes::ServiceUnavailable;
			auto row = con->sql("SELECT pwd FROM user WHERE uid = ? AND deleted_at IS NULL")
				.bind(uid).execute().fetchOne();
			if (row.isNull())
				return ErrorCodes::UidInvalid;
			hash = row[0].get<std::string>();
		}
		if (!PasswordHash::Verify(password, hash))
			return ErrorCodes::PasswdInvalid;

		auto con = pool_->Acquire();
		if (!con)
			return ErrorCodes::ServiceUnavailable;
		con->startTransaction();
		bool committed = false;
		Defer rollback([&] {
			if (!committed) {
				try { con->rollback(); }
				catch (...) {}
			}
		});

		//群创建和群主受让也锁这条账号行。
		auto account = con->sql("SELECT name, pwd FROM user WHERE uid = ? AND deleted_at IS NULL FOR UPDATE")
			.bind(uid).execute().fetchOne();
		if (account.isNull() || account[1].get<std::string>() != hash)
			return ErrorCodes::PasswdInvalid;

		auto groups = con->sql("SELECT thread_id, name FROM conversation "
			"WHERE owner_id = ? AND state = 0 AND thread_type = 2 ORDER BY thread_id LIMIT 50")
			.bind(uid).execute();
		for (auto group = groups.fetchOne(); !group.isNull(); group = groups.fetchOne())
			owned_groups.emplace_back(group[0].get<int64_t>(), group[1].get<std::string>());
		if (!owned_groups.empty())
			return ErrorCodes::OwnsActiveGroups;

		const std::string tombstone = "@deleted:" + std::to_string(uid);
		con->sql("UPDATE user SET name=?, email=?, pwd='', nick='已注销用户', "
			"`desc`='', sex=0, icon='', deleted_at=UTC_TIMESTAMP() WHERE uid=?")
			.bind(tombstone).bind(tombstone).bind(uid).execute();
		con->sql("DELETE FROM friend WHERE self_id=? OR friend_id=?")
			.bind(uid).bind(uid).execute();
		con->sql("DELETE FROM friend_apply WHERE from_uid=? OR to_uid=?")
			.bind(uid).bind(uid).execute();
		con->sql("DELETE cm FROM conversation_member cm JOIN conversation c ON c.thread_id=cm.thread_id "
			"WHERE cm.uid=? AND c.thread_type=2 AND c.state=0").bind(uid).execute();
		if (!revoke(account[0].get<std::string>()))
			return ErrorCodes::ServiceUnavailable;
		con->commit();
		committed = true;
		return ErrorCodes::Success;
	}
	catch (const MysqlError& error) {
		LOG_ERROR << "mysql error closing account: " << error.what();
		return ErrorCodes::RPCFailed;
	}
}
