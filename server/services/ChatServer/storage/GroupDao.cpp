#include "storage/MysqlDao.h"

#include "logging/Log.h"
#include "logic/ChatLimits.h"
#include "protocol/Protocol.h"

#include <algorithm>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <cstddef>
#include <ctime>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

//群权限与成员数据在同一数据库事务内核对，写入结果提供给广播层。

namespace {
std::string NextSystemMsgId()
{
	//群系统消息使用独立标识，历史和实时推送都带同一个值。
	thread_local boost::uuids::random_generator generate;
	return "sys_" + boost::uuids::to_string(generate());
}

//群成员写操作以会话行为串行化边界。
class GroupTransaction
{
public:
	explicit GroupTransaction(MysqlSession& session) : session_(session)
	{
		session_.startTransaction();
	}
	~GroupTransaction()
	{
		if (!committed_) {
			try {
				session_.rollback();
			} catch (...) {
			}
		}
	}
	void Commit()
	{
		session_.commit();
		committed_ = true;
	}

private:
	MysqlSession& session_;
	bool committed_ = false;
};

bool LockActiveGroup(MysqlSession& session, long long thread_id)
{
	//在同一事务中先锁群会话，再验证它仍处于可操作状态。
	return !session
	            .sql("SELECT thread_id FROM conversation "
	                 "WHERE thread_id = ? AND thread_type = 2 AND state = 0 FOR UPDATE")
	            .bind(thread_id)
	            .execute()
	            .fetchOne()
	            .isNull();
}

//群成员资料统一按"角色高的在前、先加入的在前"排列，资料页与消息里的名字都用这一份
bool LoadGroupMembers(
    MysqlSession& session, long long thread_id, std::vector<GroupMemberInfo>& members)
{
	members.clear(); //清空群成员列表。
	auto res =
	    session
	        .sql("SELECT cm.uid, u.name, u.nick, u.icon, u.sex, cm.role, cm.nickname, "
	             "UNIX_TIMESTAMP(cm.joined_at) "
	             "FROM conversation_member cm JOIN user u ON u.uid = cm.uid "
	             "WHERE cm.thread_id = ? ORDER BY cm.role DESC, cm.joined_at ASC, cm.uid ASC")
	        .bind(thread_id)
	        .execute();
	auto row = res.fetchOne();
	while (!row.isNull()) {
		GroupMemberInfo member;
		member.uid = row[0].get<int>();
		member.name = row[1].get<std::string>();
		member.nick = row[2].get<std::string>();
		member.icon = row[3].get<std::string>();
		member.sex = row[4].get<int>();
		member.role = row[5].get<int>();
		member.group_nick = row[6].get<std::string>();
		member.joined_at = row[7].isNull() ? 0 : row[7].get<int64_t>();
		members.push_back(std::move(member)); //追加到群成员列表。
		row = res.fetchOne();
	}
	return true;
}
}

long long MysqlDao::CreateGroup(int owner_id, const std::string& group_name,
    const std::vector<int>& members, GroupInfo& info, std::vector<GroupMemberInfo>& member_list,
    int& error)
{
	error = ErrorCodes::Success;
	member_list.clear(); //清空群成员列表。
	if (owner_id <= 0 || group_name.empty()) {
		error = ErrorCodes::GroupDenied;
		return 0;
	}

	std::vector<int> invite;
	invite.reserve(members.size());
	for (int uid : members) {
		if (uid <= 0 || uid == owner_id)
			continue;
		if (std::find(invite.begin(), invite.end(), uid) == invite.end())
			invite.push_back(uid);
	}
	if (static_cast<int>(invite.size()) + 1 > kMaxGroupMember) {
		error = ErrorCodes::GroupFull;
		return 0;
	}

	auto con = pool_->Acquire();
	if (!con) {
		error = ErrorCodes::RPCFailed;
		return 0;
	}
	try {
		//一次查询校验所有被邀请人的双向好友关系。
		//双向好友在 friend 表里是两行，行数必须正好是邀请人数的两倍；
		//只拉自己一个人的群没有这条校验，空 IN 列表会变成语法错误
		if (!invite.empty()) {
			std::string placeholders;
			for (std::size_t i = 0; i < invite.size(); ++i) {
				if (i > 0)
					placeholders += ',';
				placeholders += '?';
			}
			auto friend_row =
			    //从好友关系读取这次处理需要的数据。
			    con->sql("SELECT COUNT(*) FROM friend WHERE (self_id = ? AND friend_id IN (" +
			             placeholders + ")) OR (self_id IN (" + placeholders +
			             ") AND friend_id = ?)")
			        .bind(owner_id);
			for (int uid : invite)
				friend_row.bind(uid);
			for (int uid : invite)
				friend_row.bind(uid);
			auto checked = friend_row.bind(owner_id).execute().fetchOne();
			if (checked.isNull() || checked[0].get<int>() != static_cast<int>(invite.size()) * 2) {
				error = ErrorCodes::NotFriend;
				return 0;
			}
		}

		GroupTransaction transaction(*con);
		auto owner =
		    //从账号资料读取这次处理需要的数据。
		    con->sql("SELECT uid FROM user WHERE uid = ? AND deleted_at IS NULL FOR UPDATE")
		        .bind(owner_id)
		        .execute()
		        .fetchOne();
		if (owner.isNull()) {
			error = ErrorCodes::UidInvalid;
			return 0;
		}
		//把本次收到的数据写入会话表。
		con->sql("INSERT INTO conversation (thread_type, name, owner_id) VALUES (2, ?, ?)")
		    .bind(group_name)
		    .bind(owner_id)
		    .execute();
		auto id_row = con->sql("SELECT LAST_INSERT_ID()").execute().fetchOne();
		if (id_row.isNull()) {
			error = ErrorCodes::RPCFailed;
			return 0;
		}
		const long long thread_id = id_row[0].get<int64_t>();
		//群主与成员都写在成员表里，角色 2 表示群主
		con->sql("INSERT INTO conversation_member (thread_id, uid, role) VALUES (?, ?, 2)")
		    .bind(thread_id)
		    .bind(owner_id)
		    .execute();
		//成员一次性写入：条数在 50 以内，一条 INSERT 比逐条往返快一个量级
		if (!invite.empty()) {
			std::string member_sql =
			    "INSERT INTO conversation_member (thread_id, uid, role) VALUES ";
			for (std::size_t i = 0; i < invite.size(); ++i) {
				if (i > 0)
					member_sql += ',';
				member_sql += "(?, ?, 0)";
			}
			auto member_insert = con->sql(member_sql);
			for (int uid : invite)
				member_insert.bind(thread_id).bind(uid);
			member_insert.execute();
		}
		transaction.Commit();

		info.thread_id = thread_id;
		info.name = group_name;
		info.owner_id = owner_id;
		info.member_count = static_cast<int>(invite.size()) + 1;
		info.my_role = static_cast<int>(GroupRole::Owner);
		info.created_at = std::time(nullptr);
		LoadGroupMembers(*con, thread_id, member_list);
		return thread_id;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error creating group: " << e.what();
		error = ErrorCodes::RPCFailed;
		return 0;
	}
}

bool MysqlDao::GetGroupInfo(
    int uid, long long thread_id, GroupInfo& info, std::vector<GroupMemberInfo>& members)
{
	members.clear(); //清空群成员列表。
	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		//JOIN 成员行同时完成"是不是群成员"的校验，非成员查不到任何行
		auto row =
		    con->sql("SELECT c.name, c.notice, c.owner_id, UNIX_TIMESTAMP(c.created_at), c.icon, "
		             "cm.role, cm.muted, cm.nickname, c.icon_owner "
		             "FROM conversation c JOIN conversation_member cm "
		             "ON cm.thread_id = c.thread_id AND cm.uid = ? "
		             "WHERE c.thread_id = ? AND c.thread_type = 2 AND c.state = 0")
		        .bind(uid)
		        .bind(thread_id)
		        .execute()
		        .fetchOne();
		if (row.isNull())
			return false;

		info.thread_id = thread_id;
		info.name = row[0].get<std::string>();
		info.notice = row[1].get<std::string>();
		info.owner_id = row[2].get<int>();
		//读取落库的时间戳，界面显示时再做格式化。
		info.created_at = row[3].isNull() ? 0 : row[3].get<int64_t>();
		info.icon = row[4].isNull() ? "" : row[4].get<std::string>();
		info.my_role = row[5].get<int>();
		info.muted = row[6].get<int>() != 0;
		info.my_nick = row[7].get<std::string>(); //缓存当前账号在群里的昵称。
		info.icon_owner = row[8].get<int>();
		LoadGroupMembers(*con, thread_id, members);
		info.member_count = static_cast<int>(members.size());
		return true;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error loading group info: " << e.what();
		return false;
	}
}

//群设置更新：群名与公告需要管理员及以上；群昵称与免打扰只改自己那一行。
//群昵称走成员表，不碰 user 表，避免"改个群备注把账号昵称也改了"
int MysqlDao::UpdateGroupField(
    long long thread_id, int uid, GroupField field, const std::string& value, std::string& applied)
{
	applied = value;
	auto con = pool_->Acquire();
	if (!con)
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	try {
		GroupTransaction transaction(*con);
		if (!LockActiveGroup(*con, thread_id))
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		const int role = GetGroupRoleOn(con.Get(), thread_id, uid);
		if (role < 0)
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。

		if (field == GroupField::Name || field == GroupField::Notice || field == GroupField::Icon) {
			if (role < static_cast<int>(GroupRole::Admin))
				return ErrorCodes::GroupDenied; //当前群角色不能执行此操作。
			if (field == GroupField::Icon) {
				//头像与上传者一起写：下载时需要按上传者定位存储目录
				con->sql("UPDATE conversation SET icon = ?, icon_owner = ? "
				         "WHERE thread_id = ? AND thread_type = 2")
				    .bind(value)
				    .bind(uid)
				    .bind(thread_id)
				    .execute();
				transaction.Commit();
				return ErrorCodes::Success;
			}
			//列名来自固定分支，不接受外部拼串
			const char* column = field == GroupField::Name ? "name" : "notice";
			//写回会话表，只修改条件命中的记录。
			con->sql(std::string("UPDATE conversation SET ") + column +
			         " = ? "
			         "WHERE thread_id = ? AND thread_type = 2")
			    .bind(value)
			    .bind(thread_id)
			    .execute();
			transaction.Commit();
			return ErrorCodes::Success;
		}

		if (field == GroupField::MyNickname) {
			//写回会话成员表，只修改条件命中的记录。
			con->sql("UPDATE conversation_member SET nickname = ? WHERE thread_id = ? AND uid = ?")
			    .bind(value)
			    .bind(thread_id)
			    .bind(uid)
			    .execute();
			transaction.Commit();
			return ErrorCodes::Success;
		}

		const bool target = value == "1";
		//写回会话成员表，只修改条件命中的记录。
		con->sql("UPDATE conversation_member SET muted = ? WHERE thread_id = ? AND uid = ?")
		    .bind(target ? 1 : 0)
		    .bind(thread_id)
		    .bind(uid)
		    .execute();
		applied = target ? "1" : "0";
		transaction.Commit();
		return ErrorCodes::Success;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error updating group field: " << e.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}

//邀请成员：操作者必须是群成员，被邀请人必须是操作者的好友；
//已满 200 人直接拒绝，已在群里的跳过（重复邀请不报错，返回真正加入的人）
int MysqlDao::InviteGroupMembers(long long thread_id, int operator_uid,
    const std::vector<int>& members, std::vector<int>& added, int& member_count)
{
	added.clear();
	member_count = 0; //重置成员总数。
	auto con = pool_->Acquire();
	if (!con)
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	try {
		GroupTransaction transaction(*con);
		if (!LockActiveGroup(*con, thread_id))
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		if (GetGroupRoleOn(con.Get(), thread_id, operator_uid) < 0)
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。

		auto count_row = con->sql("SELECT COUNT(*) FROM conversation_member WHERE thread_id = ?")
		                     .bind(thread_id)
		                     .execute()
		                     .fetchOne();
		member_count = count_row.isNull() ? 0 : count_row[0].get<int>();
		if (member_count >= kMaxGroupMember)
			return ErrorCodes::GroupFull; //群成员数量已到上限。

		//一次性取回群内已有成员：逐个 COUNT 会把 50 人邀请放大成 50 次往返
		std::unordered_set<int> existing;
		{
			auto rows = con->sql("SELECT uid FROM conversation_member WHERE thread_id = ?")
			                .bind(thread_id)
			                .execute();
			auto row = rows.fetchOne();
			while (!row.isNull()) {
				existing.insert(row[0].get<int>());
				row = rows.fetchOne();
			}
		}
		std::vector<int> candidates; //去重、跳过群主自己与已在群里的人，保留调用方给的顺序
		for (int uid : members) {
			if (uid <= 0 || uid == operator_uid || existing.count(uid) > 0)
				continue;
			if (std::find(candidates.begin(), candidates.end(), uid) != candidates.end())
				continue;
			candidates.push_back(uid);
		}
		if (candidates.empty())
			return ErrorCodes::Success;

		std::string placeholders; //一条 SQL 取出候选人里与操作者互为好友的那部分
		for (std::size_t i = 0; i < candidates.size(); ++i) {
			if (i > 0)
				placeholders += ',';
			placeholders += '?';
		}
		std::unordered_set<int> mutual;
		{
			//从好友关系读取这次处理需要的数据。
			auto check = con->sql("SELECT f.friend_id FROM friend f WHERE f.self_id = ? "
			                      "AND f.friend_id IN (" +
			                      placeholders +
			                      ") "
			                      "AND EXISTS (SELECT 1 FROM friend r "
			                      "WHERE r.self_id = f.friend_id AND r.friend_id = ?)")
			                 .bind(operator_uid);
			for (int uid : candidates)
				check.bind(uid);
			auto rows = check.bind(operator_uid).execute();
			auto row = rows.fetchOne();
			while (!row.isNull()) {
				mutual.insert(row[0].get<int>());
				row = rows.fetchOne();
			}
		}

		std::vector<int> accepted;
		for (int uid : candidates) {
			if (mutual.count(uid) == 0)
				continue; //不是好友的人静默跳过，由调用方按 added 结果决定提示
			if (member_count >= kMaxGroupMember)
				break;
			accepted.push_back(uid);
			++member_count;
		}
		if (accepted.empty())
			return ErrorCodes::NotFriend; //双方好友关系不完整。

		std::string insert_sql = "INSERT INTO conversation_member (thread_id, uid, role) VALUES ";
		for (std::size_t i = 0; i < accepted.size(); ++i) {
			if (i > 0)
				insert_sql += ',';
			insert_sql += "(?, ?, 0)";
		}
		auto insert = con->sql(insert_sql);
		for (int uid : accepted)
			insert.bind(thread_id).bind(uid);
		insert.execute();
		added = accepted;
		transaction.Commit();
		return ErrorCodes::Success;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error inviting group members: " << e.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}

int MysqlDao::RemoveGroupMember(
    long long thread_id, int operator_uid, int target_uid, int& member_count)
{
	member_count = 0; //重置成员总数。
	auto con = pool_->Acquire();
	if (!con)
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	try {
		GroupTransaction transaction(*con);
		if (!LockActiveGroup(*con, thread_id))
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		const int self_role = GetGroupRoleOn(con.Get(), thread_id, operator_uid);
		if (self_role < 0)
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		const int target_role = GetGroupRoleOn(con.Get(), thread_id, target_uid);
		if (target_role < 0)
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		if (target_role == static_cast<int>(GroupRole::Owner))
			return ErrorCodes::GroupDenied; //当前群角色不能执行此操作。
		//管理员只能移除普通成员，不能互相踢；群主不受这条限制
		if (self_role == static_cast<int>(GroupRole::Admin) &&
		    target_role >= static_cast<int>(GroupRole::Admin))
			return ErrorCodes::GroupDenied; //当前群角色不能执行此操作。
		if (self_role < static_cast<int>(GroupRole::Admin))
			return ErrorCodes::GroupDenied; //当前群角色不能执行此操作。

		//按条件从会话成员表删除相关记录。
		con->sql("DELETE FROM conversation_member WHERE thread_id = ? AND uid = ?")
		    .bind(thread_id)
		    .bind(target_uid)
		    .execute();
		auto count_row = con->sql("SELECT COUNT(*) FROM conversation_member WHERE thread_id = ?")
		                     .bind(thread_id)
		                     .execute()
		                     .fetchOne();
		member_count = count_row.isNull() ? 0 : count_row[0].get<int>();
		transaction.Commit();
		return ErrorCodes::Success;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error removing group member: " << e.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}

//设/撤管理员只有群主可以操作；目标必须是普通成员或管理员，不能是群主自己
int MysqlDao::SetGroupAdmin(long long thread_id, int operator_uid, int target_uid, bool admin)
{
	auto con = pool_->Acquire();
	if (!con)
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	try {
		GroupTransaction transaction(*con);
		if (!LockActiveGroup(*con, thread_id))
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		const int self_role = GetGroupRoleOn(con.Get(), thread_id, operator_uid);
		if (self_role < 0)
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		if (self_role != static_cast<int>(GroupRole::Owner))
			return ErrorCodes::GroupDenied; //当前群角色不能执行此操作。
		const int target_role = GetGroupRoleOn(con.Get(), thread_id, target_uid);
		if (target_role < 0)
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		if (target_role == static_cast<int>(GroupRole::Owner))
			return ErrorCodes::GroupDenied; //当前群角色不能执行此操作。

		const int role =
		    admin ? static_cast<int>(GroupRole::Admin) : static_cast<int>(GroupRole::Member);
		//写回会话成员表，只修改条件命中的记录。
		con->sql("UPDATE conversation_member SET role = ? WHERE thread_id = ? AND uid = ?")
		    .bind(role)
		    .bind(thread_id)
		    .bind(target_uid)
		    .execute();
		transaction.Commit();
		return ErrorCodes::Success;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error setting group admin: " << e.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}

//退群：群主不能直接退，必须先解散或（后续版本）转让；普通成员与管理员删掉自己那一行
int MysqlDao::LeaveGroup(long long thread_id, int uid)
{
	auto con = pool_->Acquire();
	if (!con)
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	try {
		GroupTransaction transaction(*con);
		if (!LockActiveGroup(*con, thread_id))
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		const int self_role = GetGroupRoleOn(con.Get(), thread_id, uid);
		if (self_role < 0)
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		if (self_role == static_cast<int>(GroupRole::Owner))
			return ErrorCodes::GroupDenied; //当前群角色不能执行此操作。

		//按条件从会话成员表删除相关记录。
		con->sql("DELETE FROM conversation_member WHERE thread_id = ? AND uid = ?")
		    .bind(thread_id)
		    .bind(uid)
		    .execute();
		transaction.Commit();
		return ErrorCodes::Success;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error leaving group: " << e.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}

//解散：只把 conversation 标记为 state=1，成员与消息保留，便于审计与历史查看
int MysqlDao::DismissGroup(long long thread_id, int uid)
{
	auto con = pool_->Acquire();
	if (!con)
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	try {
		GroupTransaction transaction(*con);
		if (!LockActiveGroup(*con, thread_id))
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		auto row =
		    con->sql("SELECT owner_id FROM conversation WHERE thread_id = ? AND thread_type = 2")
		        .bind(thread_id)
		        .execute()
		        .fetchOne();
		if (row.isNull())
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。
		if (row[0].get<int>() != uid)
			return ErrorCodes::GroupDenied; //当前群角色不能执行此操作。

		//软删：只打标记，成员与消息都留着，供审计与保留策略处理；
		//直接删会级联掉消息，群解散后历史就再也查不到了
		con->sql("UPDATE conversation SET state = 1 "
		         "WHERE thread_id = ? AND state = 0")
		    .bind(thread_id)
		    .execute();
		transaction.Commit();
		return ErrorCodes::Success;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error dismissing group: " << e.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}

int MysqlDao::TransferGroupOwner(long long thread_id, int owner_uid, int target_uid)
{
	if (target_uid <= 0 || target_uid == owner_uid)
		return ErrorCodes::UidInvalid; //用户或会话身份无效。
	auto con = pool_->Acquire();
	if (!con)
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	try {
		GroupTransaction transaction(*con);
		auto target =
		    //从账号资料读取这次处理需要的数据。
		    con->sql("SELECT uid FROM user WHERE uid = ? AND deleted_at IS NULL FOR UPDATE")
		        .bind(target_uid)
		        .execute()
		        .fetchOne();
		if (target.isNull() || !LockActiveGroup(*con, thread_id))
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。

		auto group = con->sql("SELECT owner_id FROM conversation WHERE thread_id = ?")
		                 .bind(thread_id)
		                 .execute()
		                 .fetchOne();
		if (group[0].get<int>() != owner_uid)
			return ErrorCodes::GroupDenied; //当前群角色不能执行此操作。
		if (GetGroupRoleOn(con.Get(), thread_id, target_uid) < 0)
			return ErrorCodes::GroupNotFound; //没有可访问的目标群。

		//写回会话成员表，只修改条件命中的记录。
		con->sql("UPDATE conversation_member SET role = CASE WHEN uid = ? THEN 2 ELSE 0 END "
		         "WHERE thread_id = ? AND uid IN (?, ?)")
		    .bind(target_uid)
		    .bind(thread_id)
		    .bind(owner_uid)
		    .bind(target_uid)
		    .execute();
		//写回会话表，只修改条件命中的记录。
		con->sql("UPDATE conversation SET owner_id = ? WHERE thread_id = ?")
		    .bind(target_uid)
		    .bind(thread_id)
		    .execute();
		transaction.Commit();
		return ErrorCodes::Success;
	} catch (const MysqlError& error) {
		Log::Error() << "mysql error transferring group owner: " << error.what();
		return ErrorCodes::RPCFailed; //依赖服务请求失败。
	}
}

bool MysqlDao::AddGroupSystemMessage(
    long long thread_id, int actor, const std::string& content, ChatMessageInfo& message)
{
	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		con->startTransaction();
		con->sql("SELECT thread_id FROM conversation WHERE thread_id = ? FOR UPDATE")
		    .bind(thread_id)
		    .execute()
		    .fetchOne();
		const auto system_id = NextSystemMsgId();
		//把本次收到的数据写入消息表。
		con->sql("INSERT INTO chat_message (thread_id, sender_id, recv_id, client_msg_id, content, "
		         "msg_type, state, upload_state, mentions) VALUES (?, ?, 0, ?, ?, 4, 0, 1, '')")
		    .bind(thread_id)
		    .bind(actor)
		    .bind(system_id)
		    .bind(content)
		    .execute();
		auto id_row = con->sql("SELECT LAST_INSERT_ID()").execute().fetchOne();
		if (id_row.isNull()) {
			con->rollback();
			return false;
		}
		const long long message_id = id_row[0].get<int64_t>();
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
		message.sender_id = actor;
		message.recv_id = 0; //重置消息标识。
		message.client_msg_id = system_id;
		message.content = content;
		message.msg_type = 4;
		message.created_at = created_at;
		return true;
	} catch (MysqlError& e) {
		try {
			con->rollback();
		} catch (...) {
		}
		Log::Error() << "mysql error adding group system message: " << e.what();
		return false;
	}
}

bool MysqlDao::GetGroupMemberIds(long long thread_id, std::vector<int>& members)
{
	members.clear(); //清空群成员列表。
	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		auto res = con->sql("SELECT uid FROM conversation_member WHERE thread_id = ?")
		               .bind(thread_id)
		               .execute();
		auto row = res.fetchOne();
		while (!row.isNull()) {
			members.push_back(row[0].get<int>()); //追加到群成员列表。
			row = res.fetchOne();
		}
		return true;
	} catch (MysqlError& e) {
		Log::Error() << "mysql error loading group members: " << e.what();
		return false;
	}
}

bool MysqlDao::SaveGroupMessages(int sender_id, long long thread_id, const std::string& mentions,
    const std::vector<ChatContentItem>& contents, std::vector<ChatMessageInfo>& messages)
{
	messages.clear(); //清空这批消息。
	if (contents.empty() || thread_id <= 0)
		return true;
	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		con->startTransaction();
		//成员 + 群类型一次校验，非成员或单聊 thread 都拿不到行
		auto member =
		    con->sql("SELECT 1 FROM conversation_member cm JOIN conversation c "
		             "ON c.thread_id = cm.thread_id AND c.thread_type = 2 AND c.state = 0 "
		             "WHERE cm.thread_id = ? AND cm.uid = ? FOR UPDATE OF c")
		        .bind(thread_id)
		        .bind(sender_id)
		        .execute()
		        .fetchOne();
		if (member.isNull()) {
			con->rollback();
			return false;
		}

		//整批消息一个事务：幂等键与单聊一致，(thread_id, sender_id, client_msg_id) 唯一

		//state/upload_state 用默认值 0/1，文本消息没有资源上传状态
		std::string insert_sql =
		    "INSERT INTO chat_message (thread_id, sender_id, recv_id, client_msg_id, content, "
		    "msg_type, mentions) VALUES ";
		for (std::size_t i = 0; i < contents.size(); ++i) {
			if (i > 0)
				insert_sql += ',';
			insert_sql += "(?, ?, 0, ?, ?, ?, ?)";
		}
		insert_sql += " ON DUPLICATE KEY UPDATE message_id = LAST_INSERT_ID(message_id)";
		auto insert = con->sql(insert_sql);
		for (const auto& item : contents)
			insert.bind(thread_id)
			    .bind(sender_id)
			    .bind(item.client_msg_id)
			    .bind(item.content)
			    .bind(item.msg_type)
			    .bind(mentions);
		insert.execute();

		//与单聊一致：按客户端消息ID一次取回 id 与落库时间
		std::string select_sql = "SELECT client_msg_id, message_id, UNIX_TIMESTAMP(created_at), "
		                         "content, msg_type, state, mentions FROM chat_message "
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
			info.recv_id = 0; //设置接收者。
			info.client_msg_id = client_id;
			info.message_id = row[1].get<int64_t>();
			//读取落库的时间戳，界面显示时再做格式化。
			info.created_at = row[2].isNull() ? 0 : row[2].get<int64_t>();
			info.content = row[3].get<std::string>();
			info.msg_type = row[4].get<int>();
			info.recalled = row[5].get<int>() != 0;
			info.mentions = row[6].get<std::string>();
			row = res.fetchOne();
		}
		for (const auto& item : contents) {
			auto iter = saved.find(item.client_msg_id);
			if (iter == saved.end()) {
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
		Log::Error() << "mysql error saving group messages: " << e.what();
		return false;
	}
}

bool MysqlDao::SaveGroupResourceMessage(int sender_id, long long thread_id,
    const std::string& mentions, const std::string& client_msg_id, int msg_type,
    const std::string& content, ChatMessageInfo& message)
{
	if (msg_type < 1 || msg_type > 3)
		return false;
	auto con = pool_->Acquire();
	if (!con)
		return false;
	try {
		con->startTransaction();
		auto member =
		    con->sql("SELECT 1 FROM conversation_member cm JOIN conversation c "
		             "ON c.thread_id = cm.thread_id AND c.thread_type = 2 AND c.state = 0 "
		             "WHERE cm.thread_id = ? AND cm.uid = ? FOR UPDATE OF c")
		        .bind(thread_id)
		        .bind(sender_id)
		        .execute()
		        .fetchOne();
		if (member.isNull()) {
			con->rollback();
			return false;
		}

		//把本次收到的数据写入消息表。
		con->sql("INSERT INTO chat_message (thread_id, sender_id, recv_id, client_msg_id, content, "
		         "msg_type, upload_state, mentions) VALUES (?, ?, 0, ?, ?, ?, 0, ?) "
		         "ON DUPLICATE KEY UPDATE message_id = LAST_INSERT_ID(message_id)")
		    .bind(thread_id)
		    .bind(sender_id)
		    .bind(client_msg_id)
		    .bind(content)
		    .bind(msg_type)
		    .bind(mentions)
		    .execute();
		auto id_row = con->sql("SELECT LAST_INSERT_ID()").execute().fetchOne();
		if (id_row.isNull()) {
			con->rollback();
			return false;
		}
		const long long message_id = id_row[0].get<int64_t>();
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
		message.recv_id = 0; //重置消息标识。
		message.client_msg_id = client_msg_id;
		message.content = content;
		message.msg_type = msg_type;
		message.status = 0; //设置状态码。
		message.created_at = created_at;
		message.mentions = mentions;
		return true;
	} catch (MysqlError& e) {
		try {
			con->rollback();
		} catch (...) {
		}
		Log::Error() << "mysql error saving group resource message: " << e.what();
		return false;
	}
}

//角色检查只读成员行；不存在、已解散或不是群聊时返回 -1
int MysqlDao::GetGroupRoleOn(MysqlSession* session, long long thread_id, int uid)
{
	auto row = session
	               ->sql("SELECT cm.role FROM conversation_member cm "
	                     "JOIN conversation c ON c.thread_id = cm.thread_id AND c.thread_type = 2 "
	                     "AND c.state = 0 WHERE cm.thread_id = ? AND cm.uid = ?")
	               .bind(thread_id)
	               .bind(uid)
	               .execute()
	               .fetchOne();
	return row.isNull() ? -1 : row[0].get<int>(); //查询没有返回有效记录时，不再使用下面的列值。
}
