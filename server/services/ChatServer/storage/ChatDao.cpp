#include "storage/MysqlDao.h"

#include "database/MessageRevision.h"
#include "logging/Log.h"
#include "protocol/Protocol.h"

#include <algorithm>
#include <cstddef>
#include <ctime>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

//单聊的读写都围绕会话和成员游标进行。重复消息写入后复用已分配的服务端编号。

namespace {

bool LockPrivateThread(MysqlSession& session, long long thread_id, int sender_id, int recv_id)
{
	//在写入前锁住所属单聊，同时确认双方仍保留相互关系。
	return !session
	            .sql(
	                "SELECT 1 FROM conversation c "
	                "JOIN conversation_member sender ON sender.thread_id=c.thread_id AND sender.uid=? "
	                "JOIN conversation_member recipient ON recipient.thread_id=c.thread_id AND recipient.uid=? "
	                "WHERE c.thread_id=? AND c.thread_type=1 AND c.state=0 "
	                "AND EXISTS (SELECT 1 FROM friend f WHERE f.self_id=sender.uid AND f.friend_id=recipient.uid) "
	                "AND EXISTS (SELECT 1 FROM friend f WHERE f.self_id=recipient.uid AND f.friend_id=sender.uid) "
	                "FOR UPDATE OF c")
	            .bind(sender_id)
	            .bind(recv_id)
	            .bind(thread_id)
	            .execute()
	            .fetchOne()
	            .isNull();
}

} // namespace

int MysqlDao::AdvanceReadCursor(int uid, long long thread_id, long long message_id, int& notify_uid)
{
	notify_uid = 0;
	auto con = pool_->Acquire();
	if (!con)
		return ErrorCodes::RPCFailed; //依赖服务请求失败。

	try {
		//单聊和群聊共用成员游标；只有单聊需要找到回执接收人
		auto member =
		    con->sql("SELECT cm.last_read_message_id, peer.uid FROM conversation_member cm "
		             "JOIN conversation c ON c.thread_id = cm.thread_id AND c.state = 0 "
		             "LEFT JOIN conversation_member peer ON c.thread_type = 1 "
		             "AND peer.thread_id = cm.thread_id AND peer.uid <> cm.uid "
		             "WHERE cm.thread_id = ? AND cm.uid = ?")
		        .bind(thread_id)
		        .bind(uid)
		        .execute()
		        .fetchOne();
		if (member.isNull())
			return ErrorCodes::UidInvalid; //用户或会话身份无效。
		if (member[0].get<int64_t>() >= message_id)
			return ErrorCodes::Success;

		//游标只能指向本会话实际存在的消息；归档前后的消息编号保持一致
		auto result =
		    //写回会话成员表，只修改条件命中的记录。
		    con->sql(
		           "UPDATE conversation_member SET last_read_message_id = ? "
		           "WHERE thread_id = ? AND uid = ? AND last_read_message_id < ? AND ("
		           "EXISTS (SELECT 1 FROM chat_message WHERE message_id = ? AND thread_id = ?) OR "
		           "EXISTS (SELECT 1 FROM chat_message_archive WHERE message_id = ? AND thread_id = ?))")
		        .bind(message_id)
		        .bind(thread_id)
		        .bind(uid)
		        .bind(message_id)
		        .bind(message_id)
		        .bind(thread_id)
		        .bind(message_id)
		        .bind(thread_id)
		        .execute();
		//按受影响的行数判断数据库状态有没有实际变化。
		if (result.getAffectedItemsCount() > 0) {
			if (!member[1].isNull())
				notify_uid = member[1].get<int>();
			return ErrorCodes::Success;
		}

		//并发上报若已将游标推进到同一条或更后面，仍返回成功
		auto current =
		    con->sql(
		           "SELECT last_read_message_id FROM conversation_member WHERE thread_id = ? AND uid = ?")
		        .bind(thread_id)
		        .bind(uid)
		        .execute()
		        .fetchOne();
		return !current.isNull() && current[0].get<int64_t>() >= message_id
		           ? ErrorCodes::Success
		           : ErrorCodes::Error_Json;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error marking read: " << e.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}

//撤回自己发的消息：只允许发送者本人、2 分钟内、未撤回。
//撤回不物理删除，改为 state=1 并清空正文，双方拉历史时都只能看到提示
int MysqlDao::RecallChatMessage(int uid, long long message_id, ChatMessageInfo& message)
{
	if (uid <= 0 || message_id <= 0)
		return ErrorCodes::RecallDenied;

	auto con = pool_->Acquire();
	if (!con)
		return ErrorCodes::RPCFailed; //依赖服务请求失败。

	try {
		auto row =
		    con->sql(
		           "SELECT thread_id, sender_id, recv_id, client_msg_id, UNIX_TIMESTAMP(created_at), state "
		           "FROM chat_message WHERE message_id = ?")
		        .bind(static_cast<int64_t>(message_id))
		        .execute()
		        .fetchOne();
		//查询没有返回有效记录时，不再使用下面的列值。
		if (row.isNull() || row[1].get<int>() != uid)
			return ErrorCodes::RecallDenied;
		if (row[5].get<int>() != 0)
			return ErrorCodes::RecallDenied;

		const long long created_at = row[4].get<int64_t>(); //从结果行取入库时间。
		if (std::time(nullptr) - created_at > kRecallWindowSeconds)
			return ErrorCodes::RecallExpired;

		con->startTransaction();
		//用查到的会话号推进消息变更序号。
		const auto revision = message_revision::Advance(*con, row[0].get<int64_t>());
		auto updated =
		    //写回消息表，只修改条件命中的记录。
		    con->sql(
		           "UPDATE chat_message SET state = 1, content = '', msg_type = 0, change_seq = ? "
		           "WHERE message_id = ? AND state = 0")
		        .bind(revision)
		        .bind(static_cast<int64_t>(message_id))
		        .execute();
		con->commit();
		//通过实际改变的行数确定本次写入是否生效。
		if (updated.getAffectedItemsCount() == 0)
			return ErrorCodes::RecallDenied;

		message.message_id = message_id;
		message.thread_id = row[0].get<int64_t>();
		message.sender_id = uid;
		message.recv_id = row[2].get<int>();
		message.client_msg_id = row[3].get<std::string>();
		message.content.clear();
		message.msg_type = 0; //设置消息类型。
		message.created_at = created_at;
		message.is_read = false; //已读状态改由成员游标表示，撤回通知不需要它
		message.recalled = true; //设置撤回标记。
		return ErrorCodes::Success;
	} catch (MysqlError& e) {
		try {
			con->rollback();
		} catch (...) {
		}
		Log::Error() << "mysql error recalling message: " << e.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}

long long MysqlDao::GetOrCreatePrivateChat(int user1, int user2)
{
	//会话只对好友开放; 自己和自己不建会话
	if (user1 <= 0 || user2 <= 0 || user1 == user2)
		return 0;
	//单聊用 dm_key 去重：两人按固定顺序拼成一个键，天然避免 (A,B)/(B,A) 两条会话
	const std::string dm_key =
	    std::to_string(std::min(user1, user2)) + ":" + std::to_string(std::max(user1, user2));

	//会话通常已经存在: 先用普通查询取一次, 不开事务, 也不会给不存在的行加锁
	{
		auto con = pool_->Acquire();
		if (!con)
			return 0;
		try {
			//从好友关系读取这次处理需要的数据。
			auto friendship = con->sql("SELECT 1 FROM friend WHERE self_id = ? AND friend_id = ?")
			                      .bind(user1)
			                      .bind(user2)
			                      .execute()
			                      .fetchOne();
			if (friendship.isNull())
				return 0;

			auto existing = con->sql("SELECT thread_id FROM conversation WHERE dm_key = ?")
			                    .bind(dm_key)
			                    .execute()
			                    .fetchOne();
			if (!existing.isNull())
				return existing[0].get<int64_t>();
		} catch (MysqlError& e) {
			Log::Error() << "mysql error reading private chat: " << e.what();
			return 0;
		}
	}

	//没有会话时直接插入，由 uk_conversation_dm 唯一键决定谁创建成功：
	//不要先 SELECT ... FOR UPDATE 占位，查不到时的间隙锁会和 INSERT 形成死锁
	for (int attempt = 0; attempt < 3; ++attempt) {
		auto con = pool_->Acquire();
		if (!con)
			return 0;
		try {
			con->startTransaction();
			//把本次收到的数据写入会话表。
			con->sql("INSERT INTO conversation (thread_type, dm_key) VALUES (1, ?)")
			    .bind(dm_key)
			    .execute();
			auto id_row = con->sql("SELECT LAST_INSERT_ID()").execute().fetchOne();
			if (id_row.isNull()) {
				con->rollback();
				return 0;
			}
			const long long thread_id = id_row[0].get<int64_t>();
			//单聊两人各占一行成员记录，未读与已读游标都由这张表承载
			con->sql("INSERT INTO conversation_member (thread_id, uid) VALUES (?, ?), (?, ?)")
			    .bind(thread_id)
			    .bind(std::min(user1, user2))
			    .bind(thread_id)
			    .bind(std::max(user1, user2))
			    .execute();
			con->commit();
			return thread_id;
		} catch (MysqlError& e) {
			try {
				con->rollback();
			} catch (...) {
			}
			//并发下另一个请求先建成功：回滚后读它的 thread_id 直接复用
			try {
				auto again = con->sql("SELECT thread_id FROM conversation WHERE dm_key = ?")
				                 .bind(dm_key)
				                 .execute()
				                 .fetchOne();
				if (!again.isNull())
					return again[0].get<int64_t>();
			} catch (...) {
			}
			Log::Error() << "mysql error creating private chat: " << e.what();
		}
	}
	return 0;
}

long long MysqlDao::ArchiveChatMessages(int retention_days, int batch_size)
{
	if (retention_days < 0 || batch_size <= 0)
		return -1;

	auto con = pool_->Acquire();
	if (!con)
		return -1;
	long long total = 0;
	try {
		const auto date = con->sql("SELECT CAST(DATE_SUB(NOW(), INTERVAL ? DAY) AS CHAR)")
		                      .bind(retention_days)
		                      .execute()
		                      .fetchOne()[0]
		                      .get<std::string>();
		for (int batch = 0; batch < 20; ++batch) {
			con->startTransaction();
			auto records =
			    con->sql("SELECT message_id FROM chat_message "
			             "WHERE created_at < ? ORDER BY created_at, message_id LIMIT ? FOR UPDATE")
			        .bind(date)
			        .bind(batch_size)
			        .execute();
			std::vector<long long> ids;
			std::string placeholders;
			for (auto row = records.fetchOne(); !row.isNull(); row = records.fetchOne()) {
				ids.push_back(row[0].get<int64_t>());
				if (!placeholders.empty())
					placeholders += ',';
				placeholders += '?';
			}
			if (ids.empty()) {
				con->commit();
				break;
			}
			const auto filter = " WHERE message_id IN (" + placeholders + ")";
			//把本次收到的数据写入归档消息表。
			auto insert = con->sql(
			    "INSERT INTO chat_message_archive "
			    "(message_id, thread_id, sender_id, recv_id, client_msg_id, content, "
			    "msg_type, state, upload_state, mentions, created_at) "
			    "SELECT message_id, thread_id, sender_id, recv_id, client_msg_id, content, "
			    "msg_type, state, upload_state, mentions, created_at FROM chat_message" +
			    filter + " ON DUPLICATE KEY UPDATE message_id = chat_message_archive.message_id");
			auto remove = con->sql("DELETE FROM chat_message" + filter); //按条件从消息表删除相关记录。
			for (auto id : ids) {
				insert.bind(id);
				remove.bind(id);
			}
			insert.execute();
			const auto removed = remove.execute().getAffectedItemsCount();
			con->commit();
			total += static_cast<long long>(removed);
			if (ids.size() < static_cast<std::size_t>(batch_size))
				break;
		}
		return total;
	} catch (MysqlError& e) {
		try {
			con->rollback();
		} catch (...) {
		}
		Log::Error() << "mysql error archiving messages: " << e.what();
		return -1;
	}
}

bool MysqlDao::GetThreadSyncState(int uid, long long after, Json::Value& items, long long& next)
{
	constexpr int page_size = 80;
	auto con = pool_->Acquire();
	if (!con)
		return false;

	try {
		auto rows =
		    con->sql(
		           "SELECT c.thread_id, IF(c.last_message_at >= DATE_SUB(NOW(), INTERVAL 365 DAY),"
		           " c.last_message_id, 0), c.change_revision, COALESCE(peer.last_read_message_id, 0), "
		           "IF(u.deleted_at IS NULL, 0, u.uid) "
		           "FROM conversation_member cm JOIN conversation c ON c.thread_id=cm.thread_id "
		           "LEFT JOIN conversation_member peer ON c.thread_type=1 AND peer.thread_id=c.thread_id "
		           "AND peer.uid<>cm.uid LEFT JOIN user u ON u.uid=peer.uid "
		           "WHERE cm.uid=? AND cm.thread_id>? AND c.state=0 "
		           "ORDER BY cm.thread_id LIMIT ?")
		        .bind(uid)
		        .bind(after)
		        .bind(page_size + 1)
		        .execute();
		items = Json::arrayValue;
		next = 0;
		for (auto row = rows.fetchOne(); !row.isNull(); row = rows.fetchOne()) {
			if (items.size() == page_size) {
				next = items[page_size - 1]["thread_id"].asInt64();
				break;
			}
			Json::Value item;
			item["thread_id"] = Json::Int64(row[0].get<int64_t>());
			item["message_id"] = Json::Int64(row[1].get<int64_t>());
			item["change_seq"] = Json::Int64(row[2].get<int64_t>());
			item["peer_read"] = Json::Int64(row[3].get<int64_t>());
			const int closed_uid = row[4].get<int>();
			if (closed_uid > 0)
				item["closed_peer"] = closed_uid;
			items.append(std::move(item)); //追加到当前批次的条目。
		}
		return true;
	} catch (const MysqlError& error) {
		Log::Error() << "mysql error querying thread sync state: " << error.what();
		return false;
	}
}

bool MysqlDao::GetChatThreads(int uid, long long last_thread_id, int limit,
    std::vector<ChatThreadInfo>& threads, bool& has_more, long long last_time)
{
	threads.clear();
	has_more = false; //重置后面是否还有数据。
	limit = std::clamp(limit, 1, 100); //单页上限固定为100, 防止客户端传过大的值
	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		//成员表同时完成"我在这个会话里"的过滤；单聊对端、未读数、@我 都按
		//conversation_member.last_read_message_id 计算，不再逐条统计 is_read
		const std::string base_sql =
		    "SELECT c.thread_id, c.thread_type, UNIX_TIMESTAMP(c.last_message_at), "
		    "(c.thread_type = 1), "
		    "peer.uid, "
		    "u.name, u.nick, u.icon, u.sex, "
		    "c.name, c.owner_id, cm.role, cm.nickname, cm.muted, "
		    "IF(c.thread_type = 2, (SELECT COUNT(*) FROM conversation_member g WHERE g.thread_id = c.thread_id), 0), "
		    "unread.total, IF(c.thread_type = 2, COALESCE(unread.at_me, 0), 0), c.icon, c.icon_owner, "
		    "peer.last_read_message_id, unread.first_id, "
		    "IF(c.last_message_at >= DATE_SUB(NOW(), INTERVAL 365 DAY), c.last_message_id, 0), "
		    "c.change_revision, tail.msg_type, tail.sender_id, tail.state, "
		    "IF(tail.msg_type IN (0, 4), LEFT(tail.content, 96), ''), (f.friend_id IS NOT NULL) "
		    "FROM conversation c "
		    "JOIN conversation_member cm ON cm.thread_id = c.thread_id AND cm.uid = ? "
		    "LEFT JOIN conversation_member peer ON c.thread_type = 1 "
		    "AND peer.thread_id = c.thread_id AND peer.uid <> cm.uid "
		    "LEFT JOIN user u ON u.uid = peer.uid "
		    "LEFT JOIN friend f ON f.self_id=cm.uid AND f.friend_id=peer.uid "
		    "LEFT JOIN chat_message tail ON tail.message_id=c.last_message_id AND tail.upload_state=1 "
		    "AND tail.created_at >= DATE_SUB(NOW(), INTERVAL 365 DAY) "
		    "LEFT JOIN LATERAL (SELECT COUNT(*) AS total, MIN(m.message_id) AS first_id, "
		    "MAX(FIND_IN_SET(CAST(cm.uid AS BINARY), CAST(m.mentions AS BINARY)) > 0) AS at_me FROM chat_message m "
		    "WHERE m.thread_id = cm.thread_id AND m.message_id > cm.last_read_message_id "
		    "AND m.sender_id <> cm.uid AND m.upload_state = 1 AND m.state = 0 "
		    "AND m.created_at >= DATE_SUB(NOW(), INTERVAL 365 DAY)) unread ON TRUE "
		    "WHERE c.state = 0"; //已解散的群不再出现在会话列表里

		//三种游标分支共用未读与成员过滤
		auto bind_common = [&](MysqlStatement& stmt) { stmt.bind(uid); };
		auto parse_rows = [&](MysqlResult& res) {
			auto row = res.fetchOne();
			while (!row.isNull()) {
				if (static_cast<int>(threads.size()) == limit) {
					has_more = true;
					break;
				}
				ChatThreadInfo info;
				info.thread_id = row[0].get<int64_t>();
				info.thread_type = row[1].get<int>();
				info.updated_at = row[2].isNull() ? 0 : row[2].get<int64_t>();
				if (row[3].get<int>() != 0) {
					info.thread_type = static_cast<int>(ThreadType::Private);
					info.peer_uid = row[4].isNull() ? 0 : row[4].get<int>();
					info.peer_name = row[5].isNull() ? "" : row[5].get<std::string>();
					info.peer_nick = row[6].isNull() ? "" : row[6].get<std::string>();
					info.peer_icon = row[7].isNull() ? "" : row[7].get<std::string>();
					info.peer_sex = row[8].isNull() ? 0 : row[8].get<int>();
					info.peer_is_friend = row[27].get<int>() != 0;
					info.peer_read_message_id = row[19].isNull() ? 0 : row[19].get<int64_t>();
				} else {
					info.thread_type = static_cast<int>(ThreadType::Group);
					info.group_name = row[9].isNull() ? "" : row[9].get<std::string>();
					info.group_owner = row[10].isNull() ? 0 : row[10].get<int>();
					info.my_role = row[11].isNull() ? 0 : row[11].get<int>();
					info.muted = !row[13].isNull() && row[13].get<int>() != 0;
					info.group_member_count = row[14].isNull() ? 0 : row[14].get<int>();
					info.group_icon = row[17].isNull() ? "" : row[17].get<std::string>();
					info.group_icon_owner = row[18].isNull() ? 0 : row[18].get<int>();
				}
				info.first_unread_id = row[20].isNull() ? 0 : row[20].get<int64_t>();
				info.latest_message_id = row[21].get<int64_t>();
				info.change_seq = row[22].get<int64_t>();
				if (!row[23].isNull()) {
					info.preview_type = row[23].get<int>();
					info.preview_sender = row[24].get<int>();
					info.preview_recalled = row[25].get<int>() != 0;
					info.preview_text = row[26].get<std::string>();
				}
				info.unread = row[15].isNull() ? 0 : row[15].get<int>();
				info.at_me = !row[16].isNull() && row[16].get<int>() != 0;
				threads.push_back(std::move(info));
				row = res.fetchOne();
			}
		};

		if (last_time > 0) {
			//复合游标：同一秒内按 thread_id 继续向前，避免 ordering tie 造成重复或漏项
			const std::string sql =
			    base_sql + " AND (c.last_message_at < FROM_UNIXTIME(?) "
			               " OR (c.last_message_at = FROM_UNIXTIME(?) AND c.thread_id < ?)) "
			               "ORDER BY c.last_message_at DESC, c.thread_id DESC LIMIT ?";
			auto stmt = con->sql(sql);
			bind_common(stmt);
			auto res =
			    stmt.bind(last_time).bind(last_time).bind(last_thread_id).bind(limit + 1).execute();
			parse_rows(res);
		} else if (last_thread_id > 0) {
			//单字段游标按会话 ID 升序读取。
			const std::string sql =
			    base_sql + " AND c.thread_id > ? ORDER BY c.thread_id ASC LIMIT ?";
			auto stmt = con->sql(sql);
			bind_common(stmt);
			auto res = stmt.bind(last_thread_id).bind(limit + 1).execute();
			parse_rows(res);
		} else {
			const std::string sql =
			    base_sql + " ORDER BY c.last_message_at DESC, c.thread_id DESC LIMIT ?";
			auto stmt = con->sql(sql);
			bind_common(stmt);
			auto res = stmt.bind(limit + 1).execute();
			parse_rows(res);
		}
		return true;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error loading chat threads: " << e.what();
		return false;
	}
}

bool MysqlDao::GetChatMessages(int uid, long long thread_id, long long last_message_id, int limit,
    std::vector<ChatMessageInfo>& messages, bool& has_more, bool changes)
{
	messages.clear(); //清空这批消息。
	has_more = false; //重置后面是否还有数据。
	limit = std::clamp(limit, 1, 100); //把本页上限限制在可用范围内。
	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		//成员校验：不是会话成员拿不到任何历史，也防止用别人的 thread_id 翻记录
		auto member = con->sql("SELECT 1 FROM conversation_member WHERE thread_id = ? AND uid = ?")
		                  .bind(thread_id)
		                  .bind(uid)
		                  .execute()
		                  .fetchOne();
		if (member.isNull())
			return false;

		//单聊列表带出对端游标，用于恢复离线期间的已读状态。
		auto res =
		    con->sql(
		           std::string(
		               "SELECT m.message_id, m.sender_id, m.recv_id, m.client_msg_id, m.content, "
		               "UNIX_TIMESTAMP(m.created_at), m.msg_type, m.state, m.upload_state, m.mentions, "
		               "(peer.last_read_message_id >= m.message_id), m.change_seq "
		               "FROM chat_message m "
		               "JOIN conversation c ON c.thread_id = m.thread_id "
		               "LEFT JOIN conversation_member peer ON peer.thread_id = m.thread_id "
		               "  AND peer.uid <> ? AND c.thread_type = 1 "
		               "WHERE m.thread_id = ? AND m.created_at >= DATE_SUB(NOW(), INTERVAL 365 DAY) ") +
		           (changes ? "AND m.change_seq > ? ORDER BY m.change_seq ASC LIMIT ?"
		                    : "AND m.message_id > ? ORDER BY m.message_id ASC LIMIT ?"))
		        .bind(uid)
		        .bind(thread_id)
		        .bind(static_cast<int64_t>(last_message_id))
		        .bind(limit + 1)
		        .execute();
		auto row = res.fetchOne();
		while (!row.isNull()) {
			if (static_cast<int>(messages.size()) == limit) {
				has_more = true;
				break;
			}
			ChatMessageInfo info;
			info.message_id = row[0].get<int64_t>();
			info.thread_id = thread_id;
			info.sender_id = row[1].get<int>();
			info.recv_id = row[2].get<int>();
			info.client_msg_id = row[3].get<std::string>();
			info.content = row[4].get<std::string>();
			//读取落库的时间戳，界面显示时再做格式化。
			info.created_at = row[5].isNull() ? 0 : row[5].get<int64_t>();
			info.msg_type = row[6].get<int>();
			info.recalled = row[7].get<int>() != 0;
			info.status = row[8].get<int>();
			info.mentions = row[9].get<std::string>();
			info.is_read = row[10].get<int>() != 0;
			info.change_seq = row[11].get<int64_t>();
			messages.push_back(std::move(info)); //追加到这批消息。
			row = res.fetchOne();
		}
		return true;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error loading chat messages: " << e.what();
		return false;
	}
}

long long MysqlDao::EnsureChatThread(int sender_id, int recv_id, long long thread_id)
{
	//已有会话直接返回，归属与好友关系由调用方在写库事务前一次校验；
	//只有客户端还没拿到 thread_id 时才建会话
	if (thread_id > 0)
		return thread_id;
	return GetOrCreatePrivateChat(sender_id, recv_id);
}

//以会话、发送者和客户端消息号识别重发，回执取回数据库中已经确定的编号。
bool MysqlDao::SaveChatMessages(int sender_id, int recv_id, long long thread_id,
    const std::vector<ChatContentItem>& contents, std::vector<ChatMessageInfo>& messages)
{
	messages.clear(); //清空这批消息。
	if (contents.empty())
		return true;
	//客户端还没拿到会话ID时才走创建路径；正常聊天都带 thread_id
	if (thread_id <= 0) {
		thread_id = EnsureChatThread(sender_id, recv_id, 0);
		if (thread_id <= 0)
			return false;
	}
	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		con->startTransaction();
		if (!LockPrivateThread(*con, thread_id, sender_id, recv_id)) {
			con->rollback();
			return false;
		}

		//整批消息一个事务：要么全部拿到 message_id, 要么一条都不落库

		//批量写入时保留重复消息已经分配的 ID。
		std::string insert_sql =
		    "INSERT INTO chat_message (thread_id, sender_id, recv_id, client_msg_id, content, msg_type) "
		    "VALUES ";
		for (std::size_t i = 0; i < contents.size(); ++i) {
			if (i > 0)
				insert_sql += ',';
			insert_sql += "(?, ?, ?, ?, ?, ?)";
		}
		insert_sql += " ON DUPLICATE KEY UPDATE message_id = LAST_INSERT_ID(message_id)";
		auto insert = con->sql(insert_sql);
		for (const auto& item : contents)
			insert.bind(thread_id)
			    .bind(sender_id)
			    .bind(recv_id)
			    .bind(item.client_msg_id)
			    .bind(item.content)
			    .bind(item.msg_type);
		insert.execute();

		//批量插入不能用 LAST_INSERT_ID 推断 id（自增只保证单条语句内连续），
		//按客户端消息ID一次取回 message_id 与落库时间；重发时拿到的也是原值
		std::string select_sql =
		    "SELECT client_msg_id, message_id, UNIX_TIMESTAMP(created_at), content, msg_type, state FROM chat_message "
		    "WHERE thread_id = ? AND sender_id = ? AND client_msg_id IN (";
		for (std::size_t i = 0; i < contents.size(); ++i) {
			if (i > 0)
				select_sql += ',';
			select_sql += '?';
		}
		select_sql += ')';
		auto select = con->sql(select_sql);
		select.bind(thread_id).bind(sender_id);
		for (const auto& item : contents)
			select.bind(item.client_msg_id);
		auto res = select.execute();

		std::unordered_map<std::string, ChatMessageInfo> saved;
		auto row = res.fetchOne();
		while (!row.isNull()) {
			const auto client_id = row[0].get<std::string>();
			auto& info = saved[client_id];
			info.thread_id = thread_id;
			info.sender_id = sender_id;
			info.recv_id = recv_id;
			info.client_msg_id = client_id;
			info.message_id = row[1].get<int64_t>();
			//读取落库的时间戳，界面显示时再做格式化。
			info.created_at = row[2].isNull() ? 0 : row[2].get<int64_t>();
			info.content = row[3].get<std::string>();
			info.msg_type = row[4].get<int>();
			info.recalled = row[5].get<int>() != 0;
			row = res.fetchOne();
		}
		for (const auto& item : contents) {
			auto iter = saved.find(item.client_msg_id);
			if (iter == saved.end()) { //写入被忽略或读取失败，整批回滚
				con->rollback();
				return false;
			}
			messages.push_back(iter->second); //追加到这批消息。
		}

		long long newest_id = 0;
		long long newest_time = 0;
		for (const auto& message : messages) {
			if (message.message_id > newest_id) {
				newest_id = message.message_id;
				newest_time = message.created_at;
			}
		}
		//写回会话表，只修改条件命中的记录。
		con->sql("UPDATE conversation SET last_message_id = ?, last_message_at = FROM_UNIXTIME(?) "
		         "WHERE thread_id = ? AND last_message_id < ?")
		    .bind(static_cast<int64_t>(newest_id))
		    .bind(newest_time)
		    .bind(thread_id)
		    .bind(static_cast<int64_t>(newest_id))
		    .execute();
		con->commit();
		return true;
	} catch (MysqlError& e) {
		try {
			con->rollback();
		} catch (...) {
		}
		Log::Error() << "mysql error saving chat messages: " << e.what();
		return false;
	}
}

bool MysqlDao::SaveResourceMessage(int sender_id, int recv_id, long long thread_id,
    const std::string& client_msg_id, int msg_type, const std::string& content,
    ChatMessageInfo& message)
{
	if (msg_type < 1 || msg_type > 3)
		return false;
	//没有会话时先建；正常聊天都带 thread_id
	if (thread_id <= 0) {
		thread_id = EnsureChatThread(sender_id, recv_id, 0);
		if (thread_id <= 0)
			return false;
	}

	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		con->startTransaction();
		if (!LockPrivateThread(*con, thread_id, sender_id, recv_id)) {
			con->rollback();
			return false;
		}

		//upload_state=0 表示资源还没上传完成, 由后续资源回调改成已就绪；
		//content 对图片是资源名, 对视频/文件是文件名、大小、资源名与预览资源的 JSON
		con->sql(
		       "INSERT INTO chat_message (thread_id, sender_id, recv_id, "
		       "client_msg_id, content, msg_type, upload_state) "
		       "VALUES (?, ?, ?, ?, ?, ?, 0) ON DUPLICATE KEY UPDATE message_id = LAST_INSERT_ID(message_id)")
		    .bind(thread_id)
		    .bind(sender_id)
		    .bind(recv_id)
		    .bind(client_msg_id)
		    .bind(content)
		    .bind(msg_type)
		    .execute();
		auto id_row = con->sql("SELECT LAST_INSERT_ID()").execute().fetchOne();
		if (id_row.isNull()) {
			con->rollback();
			return false;
		}
		const long long message_id = id_row[0].get<int64_t>();
		//重发同一条时库里保留原始时间, 这里按 message_id 读回来, 不用本地时间冒充
		auto time_row =
		    con->sql("SELECT UNIX_TIMESTAMP(created_at) FROM chat_message WHERE message_id = ?")
		        .bind(static_cast<int64_t>(message_id))
		        .execute()
		        .fetchOne();
		const long long created_at = time_row.isNull() ? 0 : time_row[0].get<int64_t>();
		//写回会话表，只修改条件命中的记录。
		con->sql("UPDATE conversation SET last_message_id = ?, last_message_at = FROM_UNIXTIME(?) "
		         "WHERE thread_id = ? AND last_message_id < ?")
		    .bind(static_cast<int64_t>(message_id))
		    .bind(created_at)
		    .bind(thread_id)
		    .bind(static_cast<int64_t>(message_id))
		    .execute();
		con->commit();

		message.message_id = message_id;
		message.thread_id = thread_id;
		message.sender_id = sender_id;
		message.recv_id = recv_id;
		message.client_msg_id = client_msg_id;
		message.content = content;
		message.msg_type = msg_type;
		message.status = 0; //设置状态码。
		message.created_at = created_at;
		return true;
	} catch (MysqlError& e) {
		try {
			con->rollback();
		} catch (...) {
		}
		Log::Error() << "mysql error saving resource message: " << e.what();
		return false;
	}
}

bool MysqlDao::GetChatMessage(long long message_id, ChatMessageInfo& message)
{
	if (message_id <= 0)
		return false;

	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		auto row =
		    con->sql("SELECT message_id, thread_id, sender_id, recv_id, client_msg_id, content, "
		             "upload_state, msg_type, UNIX_TIMESTAMP(created_at), state "
		             "FROM chat_message WHERE message_id = ?")
		        .bind(static_cast<int64_t>(message_id))
		        .execute()
		        .fetchOne();
		if (row.isNull())
			return false;
		message.message_id = row[0].get<int64_t>();
		message.thread_id = row[1].get<int64_t>();
		message.sender_id = row[2].get<int>();
		message.recv_id = row[3].get<int>();
		message.client_msg_id = row[4].get<std::string>();
		message.content = row[5].get<std::string>();
		message.status = row[6].get<int>();
		message.msg_type = row[7].get<int>();
		message.created_at = row[8].get<int64_t>(); //读取落库的时间戳，界面显示时再做格式化。
		message.is_read = false; //逐条已读已被成员游标取代，通知路径不依赖它
		message.recalled = row[9].get<int>() != 0;
		return true;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error getting chat message: " << e.what();
		return false;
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
		Log::Error() << "mysql error updating chat message status: " << e.what();
		return false;
	}
}

bool MysqlDao::GetThreadType(long long thread_id, int& thread_type)
{
	thread_type = static_cast<int>(ThreadType::Private);
	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		auto row = con->sql("SELECT thread_type FROM conversation WHERE thread_id = ?")
		               .bind(thread_id)
		               .execute()
		               .fetchOne();
		if (row.isNull())
			return false;
		thread_type = row[0].get<int>();
		return true;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error loading thread type: " << e.what();
		return false;
	}
}

int MysqlDao::GetThreadTypeCached(long long thread_id)
{
	{
		std::lock_guard<std::mutex> lock(_type_mutex);
		auto iter = _type_cache.find(thread_id);
		if (iter != _type_cache.end())
			return iter->second;
	}

	//未命中才查库；查询失败或会话不存在时按单聊继续，
	//至少不会把一条本可送达的私聊消息吞掉
	int type = static_cast<int>(ThreadType::Private);
	if (!GetThreadType(thread_id, type))
		return static_cast<int>(ThreadType::Private);

	{
		std::lock_guard<std::mutex> lock(_type_mutex);
		//同一 thread 的并发未命中可能重复插入，只有第一次插入才记入淘汰队列
		if (_type_cache.emplace(thread_id, type).second) {
			_type_order.push_back(thread_id);
			if (_type_cache.size() > kThreadTypeCacheMax) {
				_type_cache.erase(_type_order.front());
				_type_order.pop_front();
			}
		}
	}
	return type;
}
