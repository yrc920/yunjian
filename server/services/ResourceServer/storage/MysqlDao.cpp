#include "storage/MysqlDao.h"

#include "database/MessageRevision.h"
#include "logging/Log.h"
#include "protocol/JsonUtil.h"

#include <cstdlib>
#include <memory>
#include <string>

//数据库用于校验资源引用和更新落盘状态，文件本体由存储线程管理。

MysqlDao::MysqlDao()
{
	//连接参数从 [Mysql] 段读：Host/Port/User/Passwd/Schema，可选 QueryTimeoutMs/PoolSize
	//6 条长连接由后台线程巡检
	pool_.reset(new MysqlPool(MysqlPoolOptionsFromConfig(6, "ResourceServer")));
}

MysqlDao::~MysqlDao()
{
	pool_->Close(); //先停巡检线程再释放连接，避免析构时还有线程在借连接
}

std::shared_ptr<UserInfo> MysqlDao::GetUser(int uid)
{
	auto con = pool_->Acquire(); //从池里借一条会话
	if (!con)
		return nullptr; //连接池已停

	try {
		auto res =
		    //从账号资料读取这次处理需要的数据。
		    con->sql(
		           "SELECT uid, name, email, nick, `desc`, sex, icon FROM user WHERE uid = ?") //只查需要的列
		        .bind(uid)
		        .execute();
		auto row = res.fetchOne(); //按uid查询最多一行
		if (row.isNull())
			return nullptr; //用户不存在

		auto info = std::make_shared<UserInfo>(); //按列顺序回填
		info->uid = row[0].get<int>();
		info->name = row[1].get<std::string>();
		info->email = row[2].get<std::string>();
		info->nick = row[3].get<std::string>();
		info->desc = row[4].get<std::string>();
		info->sex = row[5].get<int>();
		info->icon = row[6].get<std::string>(); //刚写入的头像文件名
		return info;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error in GetUser: " << e.what();
		return nullptr;
	}
}

bool MysqlDao::UpdateUserIcon(int uid, const std::string& icon)
{
	auto con = pool_->Acquire();
	if (!con)
		return false;

	try {
		con->sql("UPDATE user SET icon = ? WHERE uid = ?") //只改头像字段
		    .bind(icon)
		    .bind(uid)
		    .execute();
		//同一个头像重复提交时affected rows为0，但语句本身成功，按成功返回
		return true;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error in UpdateUserIcon: " << e.what();
		return false;
	}
}

bool MysqlDao::CanAccessResource(
    int requester, int owner, const std::string& name, long long message_id)
{
	if (requester <= 0 || owner <= 0 || name.empty() || message_id < 0)
		return false;

	auto con = pool_->Acquire();
	if (!con)
		return false;

	try {
		if (message_id == 0) {
			auto icon =
			    //从账号资料读取这次处理需要的数据。
			    con->sql("SELECT 1 FROM user WHERE uid = ? AND icon = ? AND deleted_at IS NULL")
			        .bind(owner)
			        .bind(name)
			        .execute()
			        .fetchOne();
			if (!icon.isNull())
				return true;

			return !con->sql(
			               "SELECT 1 FROM conversation c "
			               "JOIN conversation_member cm ON cm.thread_id = c.thread_id "
			               "WHERE c.thread_type = 2 AND c.state = 0 AND c.icon_owner = ? AND c.icon = ? "
			               "AND cm.uid = ? LIMIT 1")
			            .bind(owner)
			            .bind(name)
			            .bind(requester)
			            .execute()
			            .fetchOne()
			            .isNull();
		}

		auto row =
		    con->sql(
		           "SELECT m.msg_type, m.content FROM ("
		           "SELECT thread_id, sender_id, msg_type, content, state, upload_state FROM chat_message "
		           "WHERE message_id = ? UNION ALL "
		           "SELECT thread_id, sender_id, msg_type, content, state, upload_state FROM chat_message_archive "
		           "WHERE message_id = ?) m "
		           "JOIN conversation c ON c.thread_id = m.thread_id AND c.state = 0 "
		           "JOIN conversation_member cm ON cm.thread_id = m.thread_id AND cm.uid = ? "
		           "WHERE m.sender_id = ? AND m.state = 0 AND m.upload_state = 1 LIMIT 1")
		        .bind(message_id)
		        .bind(message_id)
		        .bind(requester)
		        .bind(owner)
		        .execute()
		        .fetchOne();
		if (row.isNull())
			return false;

		const int type = row[0].get<int>();
		const auto content = row[1].get<std::string>(); //从结果行取消息正文。
		if (type == 1)
			return content == name;
		if (type != 2 && type != 3)
			return false;
		Json::Value meta;
		if (!JsonFromString(content, meta) || !meta.isObject())
			return false;
		return meta["resource"].asString() == name ||
		       (type == 2 && meta["thumb"].asString() == name);
	} catch (const MysqlError& error) {
		Log::Error() << "mysql error checking resource access: " << error.what();
		return false;
	}
}

bool MysqlDao::HasResourceReference(int owner, const std::string& name)
{
	auto con = pool_->Acquire();
	if (!con)
		return true;

	try {
		//一次读取同时覆盖热库与归档，归档事务搬迁中也不会出现两个表都查不到。
		const std::string matches =
		    " WHERE sender_id=? AND msg_type IN (1,2,3) AND state=0 AND "
		    "CASE WHEN msg_type=1 THEN content=? "
		    "WHEN JSON_VALID(content) THEN "
		    "BINARY LOWER(JSON_UNQUOTE(JSON_EXTRACT(content,'$.resource'))) = BINARY LOWER(?) "
		    "OR BINARY LOWER(JSON_UNQUOTE(JSON_EXTRACT(content,'$.thumb'))) = BINARY LOWER(?) "
		    "ELSE TRUE END LIMIT 1";
		//从账号资料读取这次处理需要的数据。
		auto row = con->sql("SELECT 1 FROM user WHERE uid=? AND icon=? "
		                    "UNION ALL SELECT 1 FROM conversation WHERE icon_owner=? AND icon=? "
		                    "UNION ALL (SELECT 1 FROM chat_message" +
		                    matches +
		                    ") "
		                    "UNION ALL (SELECT 1 FROM chat_message_archive" +
		                    matches + ") LIMIT 1")
		               .bind(owner)
		               .bind(name)
		               .bind(owner)
		               .bind(name)
		               .bind(owner)
		               .bind(name)
		               .bind(name)
		               .bind(name)
		               .bind(owner)
		               .bind(name)
		               .bind(name)
		               .bind(name)
		               .execute()
		               .fetchOne();
		return !row.isNull();
	} catch (const MysqlError& error) {
		Log::Error() << "mysql error checking stored resource references: " << error.what();
		return true;
	}
}

bool MysqlDao::UpdateChatMessageStatus(
    long long message_id, int sender, const std::string& resource)
{
	auto con = pool_->Acquire();
	if (!con)
		return false;

	try {
		return message_revision::MarkUploaded(*con, message_id, sender, resource);
	} catch (MysqlError& e) {
		Log::Error() << "mysql error in UpdateChatMessageStatus: " << e.what();
		return false;
	}
}
