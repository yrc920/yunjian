#pragma once

#include "database/MysqlSession.h"
#include "protocol/JsonUtil.h"

#include <string>

//资源就绪和消息撤回都要推进变更编号，历史同步据此补上此前没有看到的状态。

namespace message_revision {

//调用方持有事务，变更序号与消息状态一起提交。
inline long long Advance(MysqlSession& session, long long thread)
{
	//构造这条业务操作的 SQL，下面按占位顺序绑定参数。
	session.sql("UPDATE conversation SET change_revision = change_revision + 1 WHERE thread_id = ?")
	    .bind(thread)
	    .execute();
	return session.sql("SELECT change_revision FROM conversation WHERE thread_id = ?")
	    .bind(thread)
	    .execute()
	    .fetchOne()[0]
	    .get<int64_t>();
}

inline bool MarkUploaded(
    MysqlSession& session, long long message, int sender, const std::string& name)
{
	const auto row =
	    session
	        .sql(
	            "SELECT thread_id, upload_state, msg_type, content FROM chat_message "
	            "WHERE message_id = ? AND sender_id = ? AND state = 0 AND msg_type BETWEEN 1 AND 3")
	        .bind(message)
	        .bind(sender)
	        .execute()
	        .fetchOne();
	if (row.isNull())
		return false;
	const auto content = row[3].get<std::string>(); //从结果行取消息正文。
	Json::Value meta;
	if (row[2].get<int>() == 1 ? content != name
	                           : !JsonFromString(content, meta) || !meta.isObject() ||
	                                 meta.get("resource", "").asString() != name)
		return false;
	if (row[1].get<int>() == 1)
		return true;

	session.startTransaction();
	try {
		const auto revision = Advance(session, row[0].get<int64_t>()); //用查到的会话号推进消息变更序号。
		const auto updated = session
		                         .sql("UPDATE chat_message SET upload_state = 1, change_seq = ? "
		                              "WHERE message_id = ? AND sender_id = ? AND state = 0")
		                         .bind(revision)
		                         .bind(message)
		                         .bind(sender)
		                         .execute();
		session.commit();
		return updated.getAffectedItemsCount() > 0; //通过实际改变的行数确定本次写入是否生效。
	} catch (...) {
		try {
			session.rollback();
		} catch (...) {
		}
		throw;
	}
}

} // namespace message_revision
