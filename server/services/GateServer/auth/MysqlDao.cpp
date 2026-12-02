#include "auth/MysqlDao.h"

#include "auth/PasswordHash.h"
#include "database/MysqlPool.h"
#include "logging/Log.h"
#include "protocol/Protocol.h"
#include "util/Defer.h"

#include <cstdlib>
#include <functional>
#include <string>
#include <utility>
#include <vector>

//网关只负责账号认证的数据操作。签发令牌前再次核对口令记录，防止改密与登录交叉生效。

MysqlDao::MysqlDao()
{
	//连接参数从 [Mysql] 段读：Host/Port/User/Passwd/Schema，可选 QueryTimeoutMs/PoolSize
	pool_.reset(new MysqlPool(MysqlPoolOptionsFromConfig(8, "GateServer")));
}

MysqlDao::~MysqlDao()
{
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
		auto exists = con->sql("SELECT 1 FROM user WHERE name = ? OR email = ? LIMIT 1")
		                  .bind(name)
		                  .bind(email)
		                  .execute()
		                  .fetchOne();
		if (!exists.isNull()) {
			return 0; //用户名或邮箱已存在
		}

		//把本次收到的数据写入账号资料。
		con->sql("INSERT INTO user (name, email, pwd) VALUES (?, ?, ?)")
		    .bind(name)
		    .bind(email)
		    .bind(stored_pwd)
		    .execute();
		auto id_row = con->sql("SELECT LAST_INSERT_ID()").execute().fetchOne();
		if (id_row.isNull()) {
			return -1;
		}
		const int uid = id_row[0].get<int>();
		return uid;
	} catch (MysqlError& e) {
		//并发注册同一 name/email 时唯一键会拒绝，按"已存在"返回，不当成服务端故障
		const std::string message = e.what();
		if (message.find("Duplicate entry") != std::string::npos) {
			return 0;
		}
		Log::Error() << "mysql error: " << e.what();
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
	} catch (MysqlError& e) {
		return false;
	}
}

int MysqlDao::ResetPassword(const std::string& name, const std::string& email,
    const std::string& password, int& uid, const std::function<int(int)>& revoke)
{
	const auto hash = PasswordHash::Hash(password);
	auto con = pool_->Acquire();
	if (hash.empty() || !con)
		return ErrorCodes::ServiceUnavailable; //依赖暂时不可用。
	try {
		con->startTransaction();
		const auto row =
		    //从账号资料读取这次处理需要的数据。
		    con->sql(
		           "SELECT uid FROM user WHERE name=? AND email=? AND deleted_at IS NULL FOR UPDATE")
		        .bind(name)
		        .bind(email)
		        .execute()
		        .fetchOne();
		if (row.isNull()) {
			con->rollback();
			return ErrorCodes::EmailNotMatch;
		}
		uid = row[0].get<int>();
		//写回账号资料，只修改条件命中的记录。
		con->sql("UPDATE user SET pwd=? WHERE uid=?").bind(hash).bind(uid).execute();
		const int result = revoke(uid);
		if (result == ErrorCodes::Success)
			con->commit();
		else
			con->rollback();
		return result;
	} catch (const MysqlError& error) {
		try {
			con->rollback();
		} catch (...) {
		}
		Log::Error() << "mysql error resetting password: " << error.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}

//密码通过验证之后，账号可能又发生改密或注销。签发前在账号行上复核一次凭据。
bool MysqlDao::WithCurrentCredential(const UserInfo& user, const std::function<void()>& issue)
{
	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		con->startTransaction();
		const auto row =
		    //从账号资料读取这次处理需要的数据。
		    con->sql("SELECT pwd FROM user WHERE uid=? AND deleted_at IS NULL FOR UPDATE")
		        .bind(user.uid)
		        .execute()
		        .fetchOne();
		const bool current = !row.isNull() && row[0].get<std::string>() == user.pwd; //从结果行取当前时间。
		if (current)
			issue();
		con->commit();
		return current;
	} catch (const MysqlError& error) {
		try {
			con->rollback();
		} catch (...) {
		}
		Log::Error() << "mysql error checking login credential: " << error.what();
		return false;
	}
}

bool MysqlDao::CheckPwd(
    const std::string& email, const std::string& pwd, UserInfo& userInfo, bool& db_error)
{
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
			auto res =
			    //从账号资料读取这次处理需要的数据。
			    con->sql("SELECT uid, name, pwd FROM user WHERE email = ? AND deleted_at IS NULL")
			        .bind(email)
			        .execute();

			auto row = res.fetchOne();
			//未查到该邮箱对应的用户, 按密码不匹配处理
			if (row.isNull())
				return false;

			userInfo.uid = row[0].get<int>();
			userInfo.name = row[1].get<std::string>();
			userInfo.email = email;
			stored_pwd = row[2].get<std::string>();
			userInfo.pwd = stored_pwd;
		} catch (MysqlError& e) {
			db_error = true; //查询本身失败（连接断开、SQL 错误）属于服务端故障
			Log::Error() << "mysql error: " << e.what();
			return false;
		}
	}

	const bool valid = PasswordHash::Verify(pwd, stored_pwd);
	if (!valid)
		return false;

	//验证通过后，将不符合当前策略的哈希重新计算。
	//升级是附加动作，拿不到连接或写失败都不影响本次登录
	if (PasswordHash::NeedsRehash(stored_pwd)) {
		const auto upgraded = PasswordHash::Hash(pwd);
		if (!upgraded.empty()) {
			auto con = pool_->Acquire();
			if (con) {
				try {
					auto updated =
					    //写回账号资料，只修改条件命中的记录。
					    con->sql(
					           "UPDATE user SET pwd = ? WHERE uid = ? AND deleted_at IS NULL AND pwd = ?")
					        .bind(upgraded)
					        .bind(userInfo.uid)
					        .bind(stored_pwd)
					        .execute();
					//通过实际改变的行数确定本次写入是否生效。
					if (updated.getAffectedItemsCount() > 0)
						userInfo.pwd = upgraded;
				} catch (MysqlError& e) {
					Log::Error() << "password rehash update failed: " << e.what();
				}
			}
		}
	}
	return true;
}

//校验通过后在同一事务检查群归属并清理账号。数据库尚未确认成功时，界面不能退出到登录页。
int MysqlDao::CloseAccount(int uid, const std::string& password,
    std::vector<std::pair<long long, std::string>>& owned_groups,
    const std::function<bool(const std::string&)>& revoke)
{
	std::string hash;
	try {
		{
			auto con = pool_->Acquire();
			if (!con)
				return ErrorCodes::ServiceUnavailable; //依赖暂时不可用。
			//从账号资料读取这次处理需要的数据。
			auto row = con->sql("SELECT pwd FROM user WHERE uid = ? AND deleted_at IS NULL")
			               .bind(uid)
			               .execute()
			               .fetchOne();
			if (row.isNull())
				return ErrorCodes::UidInvalid; //用户或会话身份无效。
			hash = row[0].get<std::string>();
		}
		if (!PasswordHash::Verify(password, hash))
			return ErrorCodes::PasswdInvalid; //密码校验没有通过。

		auto con = pool_->Acquire();
		if (!con)
			return ErrorCodes::ServiceUnavailable; //依赖暂时不可用。
		con->startTransaction();
		bool committed = false;
		Defer rollback([&] {
			if (!committed) {
				try {
					con->rollback();
				} catch (...) {
				}
			}
		});

		//群创建和群主受让也锁这条账号行。
		auto account =
		    //从账号资料读取这次处理需要的数据。
		    con->sql("SELECT name, pwd FROM user WHERE uid = ? AND deleted_at IS NULL FOR UPDATE")
		        .bind(uid)
		        .execute()
		        .fetchOne();
		if (account.isNull() || account[1].get<std::string>() != hash)
			return ErrorCodes::PasswdInvalid; //密码校验没有通过。

		auto groups =
		    con->sql(
		           "SELECT thread_id, name FROM conversation "
		           "WHERE owner_id = ? AND state = 0 AND thread_type = 2 ORDER BY thread_id LIMIT 50")
		        .bind(uid)
		        .execute();
		for (auto group = groups.fetchOne(); !group.isNull(); group = groups.fetchOne())
			owned_groups.emplace_back(group[0].get<int64_t>(), group[1].get<std::string>());
		if (!owned_groups.empty())
			return ErrorCodes::OwnsActiveGroups;

		const std::string tombstone = ClosedAccountName(uid);
		//写回账号资料，只修改条件命中的记录。
		con->sql("UPDATE user SET name=?, email=?, pwd='', nick='已注销用户', "
		         "`desc`='', sex=0, icon='', deleted_at=UTC_TIMESTAMP() WHERE uid=?")
		    .bind(tombstone)
		    .bind(tombstone)
		    .bind(uid)
		    .execute();
		//按条件从好友关系删除相关记录。
		con->sql("DELETE FROM friend WHERE self_id=? OR friend_id=?").bind(uid).bind(uid).execute();
		//按条件从申请表删除相关记录。
		con->sql("DELETE FROM friend_apply WHERE from_uid=? OR to_uid=?")
		    .bind(uid)
		    .bind(uid)
		    .execute();
		//按条件从会话成员表删除相关记录。
		con->sql(
		       "DELETE cm FROM conversation_member cm JOIN conversation c ON c.thread_id=cm.thread_id "
		       "WHERE cm.uid=? AND c.thread_type=2 AND c.state=0")
		    .bind(uid)
		    .execute();
		if (!revoke(account[0].get<std::string>()))
			return ErrorCodes::ServiceUnavailable; //依赖暂时不可用。
		con->commit();
		committed = true;
		return ErrorCodes::Success;
	} catch (const MysqlError& error) {
		Log::Error() << "mysql error closing account: " << error.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}
