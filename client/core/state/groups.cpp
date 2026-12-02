#include "core/store/localstore.h"
#include "groupdata.h"
#include "userdata.h"
#include "usermgr.h"

#include <memory>
#include <mutex>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QUrl>
#include <QVector>

//群资料、成员与消息历史分别更新。移出或解散只改变会话可操作状态。

namespace {
StoredGroup storedFromGroup(const GroupInfo &group)
{
    StoredGroup stored;
    stored.thread_id = group._thread_id;
    stored.name = group._name;
    stored.notice = group._notice;
    stored.owner_id = group._owner_id;
    stored.my_role = group._my_role;
    stored.my_nick = group._my_nick;
    stored.muted = group._muted;
    stored.left_state = group._left_state;
    stored.member_count = group._member_count;
    stored.created_at = group._created_at;
    return stored;
}

StoredMember storedFromMember(qint64 thread_id, const GroupMember &member)
{
    StoredMember stored;
    stored.thread_id = thread_id;
    stored.uid = member._uid;
    stored.role = member._role;
    stored.group_nick = member._group_nick;
    stored.joined_at = member._joined_at;
    stored.name = member._name;
    stored.nick = member._nick;
    stored.icon = member._icon;
    stored.sex = member._sex;
    return stored;
}
}

void UserMgr::EnsureGroup(qint64 thread_id)
{
    if (thread_id <= 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (_group_map.contains(thread_id))
        return;
    auto group = std::make_shared<GroupInfo>(thread_id);
    group->_name = QStringLiteral("群聊");
    _group_map[thread_id] = group;
    _group_list.push_back(group); //追加到群聊索引。
    LocalStore::GetInstance()->SaveGroup(storedFromGroup(*group));
    emit GroupListChanged();
}

void UserMgr::SetGroupIcon(qint64 thread_id, const QString &icon)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (thread_id <= 0 || _group_icon_paths.value(thread_id) == icon)
        return;
    _group_icon_paths.insert(thread_id, icon);
    emit GroupIconChanged(thread_id); //会话模型只刷新这一行
}

QString UserMgr::GroupIconPath(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _group_icon_paths.value(thread_id);
}

//被移出群或群解散后，保留会话和本地消息。
void UserMgr::MarkGroupLeft(qint64 thread_id, int state)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto group = _group_map.value(thread_id);
    if (!group || state <= 0 || group->_left_state == state)
        return;
    group->_left_state = state;
    _unread.remove(thread_id); //按键移除未读计数。
    _at_me_threads.remove(thread_id);
    auto store = LocalStore::GetInstance();
    store->SaveGroup(storedFromGroup(*group));
    store->SaveThreadUnread(thread_id, 0, false);
    emit GroupInfoChanged(thread_id);
    emit GroupListChanged();
    emit UnreadChanged();
}

//登录时做差集：本地有、服务端会话列表里没有的群，说明已被移出或解散。
//只标状态不删数据——用户还能翻历史，什么时候清由他自己决定
void UserMgr::MarkMissingGroupsLeft(const QSet<qint64> &alive_threads)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto store = LocalStore::GetInstance();
    bool changed = false;
    for (const auto &group : _group_list) {
        if (!group || group->_left_state != 0 || alive_threads.contains(group->_thread_id))
            continue;
        group->_left_state = 3;
        store->SaveGroup(storedFromGroup(*group));
        emit GroupInfoChanged(group->_thread_id);
        changed = true;
    }
    if (changed) {
        emit GroupListChanged();
        emit UnreadChanged();
    }
}

void UserMgr::UpsertGroupThread(const QJsonObject &item)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    const qint64 thread_id = item.value("thread_id").toVariant().toLongLong();
    if (thread_id <= 0)
        return;

    auto group = _group_map.value(thread_id);
    const bool created = !group;
    if (created) {
        group = std::make_shared<GroupInfo>(thread_id);
        _group_map[thread_id] = group;
        _group_list.push_back(group); //追加到群聊索引。
    }
    group->_name = item.value("group_name").toString(); //把收到的名称记入该对象。
    if (group->_name.isEmpty())
        group->_name = QStringLiteral("群聊");
    group->_owner_id = item.value("owner").toInt(); //把收到的资源或群的所有者 UID记入该对象。
    group->_icon = item.value("icon").toString(); //把收到的头像资源记入该对象。
    group->_icon_owner = item.value("icon_owner").toInt(); //把收到的资源所有者记入该对象。
    group->_member_count = item.value("member_count").toInt(); //把收到的成员总数记入该对象。
    group->_my_role = item.value("my_role").toInt(); //把收到的本人在群里的角色记入该对象。
    //会话列表里出现且带我的角色，说明我又是成员了（被重新拉回群）：离开标记要清掉
    if (item.contains("my_role"))
        group->_left_state = 0; //设置群离开状态。
    group->_muted = item.value("muted").toBool(); //把收到的免打扰标记记入该对象。
    //服务端会话列表暂不下发 at_me：字段缺省时保留本地记录，
    //否则每次登录都会把"[有人@我]"清掉，未读还在但提醒没了
    if (item.contains("at_me"))
        group->_at_me = item.value("at_me").toBool();
    group->_last_time = item.value("time").toVariant().toLongLong(); //把收到的最近活动时间记入该对象。
    group->_chat_thread->_thread_id = thread_id;

    group->_chat_thread->_first_unread_id = item.value("first_unread_id").toInteger();
    const int unread = item.value("unread").toInt(0);
    if (unread > 0)
        _unread[thread_id] = unread;
    else
        _unread.remove(thread_id); //按键移除未读计数。
    if (group->_at_me)
        _at_me_threads.insert(thread_id);
    else
        _at_me_threads.remove(thread_id);

    auto store = LocalStore::GetInstance();
    store->SaveGroup(storedFromGroup(*group));
    store->SaveThreadTime(thread_id, group->_last_time);
    store->SaveThreadUnread(thread_id, unread, group->_at_me);
    if (created)
        emit GroupListChanged();
    emit UnreadChanged();
}

//群资料：名称、公告、我的角色与免打扰。5004 与 5009 info 共用这一条路径
void UserMgr::ApplyGroupProfile(const QJsonObject &group_json)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    const qint64 thread_id = group_json.value("thread_id").toVariant().toLongLong();
    auto group = _group_map.value(thread_id);
    if (!group) {
        //收到未知群的资料（刚被邀请）：先建对象，成员列表由后续 5004 补齐
        group = std::make_shared<GroupInfo>(thread_id);
        _group_map[thread_id] = group;
        _group_list.push_back(group); //追加到群聊索引。
        emit GroupListChanged();
    }
    if (group_json.contains("name"))
        group->_name = group_json.value("name").toString(); //取出本次处理用的显示名。
    if (group_json.contains("notice"))
        group->_notice = group_json.value("notice").toString(); //取出本次处理用的窗口中断提示。
    if (group_json.contains("icon"))
        group->_icon = group_json.value("icon").toString(); //取出本次处理用的头像资源。
    if (group_json.contains("icon_owner"))
        group->_icon_owner = group_json.value("icon_owner").toInt(); //取出本次处理用的资源所有者。
    if (group_json.contains("owner"))
        group->_owner_id = group_json.value("owner").toInt(); //取出本次处理用的资源或群的所有者 UID。
    if (group_json.contains("member_count"))
        group->_member_count = group_json.value("member_count").toInt(); //取出本次处理用的成员总数。
    if (group_json.contains("my_role")) {
        group->_my_role = group_json.value("my_role").toInt(); //取出本次处理用的本人在群里的角色。
        group->_left_state = 0; //重新入群后资料能拉到，说明成员身份已恢复
    }
    if (group_json.contains("muted"))
        group->_muted = group_json.value("muted").toBool(); //取出本次处理用的免打扰标记。
    if (group_json.contains("my_nick"))
        group->_my_nick = group_json.value("my_nick").toString(); //取出本次处理用的本人的群昵称。
    if (group_json.contains("created_at"))
        //取出本次处理用的入库时间。
        group->_created_at = group_json.value("created_at").toVariant().toLongLong();
    group->_chat_thread->_thread_id = thread_id;
    LocalStore::GetInstance()->SaveGroup(storedFromGroup(*group));
    emit GroupInfoChanged(thread_id);
}

void UserMgr::SetGroupMembers(qint64 thread_id, const QJsonArray &members)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto group = _group_map.value(thread_id);
    if (!group)
        return;
    group->_member_map.clear();
    for (const auto &value : members) {
        const QJsonObject item = value.toObject();
        const int uid = item.value("uid").toInt();
        if (uid <= 0)
            continue;
        group->_member_map.insert(
            uid, GroupMember(uid, item.value("name").toString(), item.value("nick").toString(),
                     item.value("icon").toString(), item.value("sex").toInt(),
                     item.value("role").toInt(), item.value("group_nick").toString(),
                     item.value("joined_at").toVariant().toLongLong()));
    }
    if (group->_member_count <= 0)
        group->_member_count = group->_member_map.size();
    QVector<StoredMember> stored;
    stored.reserve(group->_member_map.size());
    for (auto it = group->_member_map.cbegin(); it != group->_member_map.cend(); ++it)
        stored.push_back(storedFromMember(thread_id, it.value()));
    LocalStore::GetInstance()->SaveMembers(thread_id, stored);
    emit GroupInfoChanged(thread_id);
}

void UserMgr::AddGroupMember(qint64 thread_id, const GroupMember &member)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto group = _group_map.value(thread_id);
    if (!group || member._uid <= 0)
        return;
    group->_member_map.insert(member._uid, member);
    LocalStore::GetInstance()->SaveMember(storedFromMember(thread_id, member));
    emit GroupInfoChanged(thread_id);
}

//人数单独更新，成员资料还在拉取时也可以先显示正确总数。
void UserMgr::SetGroupMemberCount(qint64 thread_id, int count)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto group = _group_map.value(thread_id);
    if (!group || count < 0)
        return;
    group->_member_count = count;
    LocalStore::GetInstance()->SaveGroup(storedFromGroup(*group));
    emit GroupInfoChanged(thread_id);
}

std::shared_ptr<GroupInfo> UserMgr::GetGroup(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _group_map.value(thread_id);
}

int UserMgr::GroupCount() const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return static_cast<int>(_group_list.size());
}

std::shared_ptr<GroupInfo> UserMgr::GroupAt(int index) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (index < 0 || index >= static_cast<int>(_group_list.size()))
        return nullptr;
    return _group_list[index];
}

//群消息里的发送者显示名：群昵称 > 好友备注 > 昵称 > 用户名。
//成员已退群时回落到"群成员"，不能把别人的私聊备注带进群
QString UserMgr::GroupSenderName(qint64 thread_id, int uid) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto group = _group_map.value(thread_id);
    if (!group)
        return QString::number(uid);
    const GroupMember *member = group->Member(uid);
    if (!member) {
        //成员表还没拉回来时先用好友备注/昵称，至少不会把熟人显示成"群成员"
        auto friend_info = _friend_map.value(uid);
        if (friend_info)
            return DisplayName(friend_info->_back, friend_info->_nick, friend_info->_name);
        return QStringLiteral("群成员");
    }
    auto friend_info = _friend_map.value(uid);
    const QString remark = friend_info ? friend_info->_back : QString();
    if (!member->_group_nick.isEmpty())
        return member->_group_nick;
    return DisplayName(remark, member->_nick, member->_name);
}

QString UserMgr::GroupSenderIcon(qint64 thread_id, int uid) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    //好友头像有本机缓存，优先用它；不是好友时再用成员资料里的服务端字段
    auto friend_info = _friend_map.value(uid);
    if (friend_info && !friend_info->_icon.isEmpty())
        return friend_info->_icon;
    auto group = _group_map.value(thread_id);
    if (!group)
        return {};
    const GroupMember *member = group->Member(uid);
    return member ? member->_icon : QString();
}

void UserMgr::SetGroupMuted(qint64 thread_id, bool muted)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto group = _group_map.value(thread_id);
    if (!group || group->_muted == muted)
        return;
    group->_muted = muted;
    auto store = LocalStore::GetInstance();
    store->SaveGroup(storedFromGroup(*group));
    store->SaveThreadUnread(
        thread_id, _unread.value(thread_id, 0), _at_me_threads.contains(thread_id));
    emit GroupInfoChanged(thread_id);
    emit GroupListChanged();
    emit UnreadChanged(); //角标口径与免打扰有关，开关后立即重算
}
