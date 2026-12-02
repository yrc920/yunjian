#include "chatbridge.h"

#include "core/service/fileservice.h"
#include "core/service/groupservice.h"
#include "core/state/groupdata.h"
#include "core/state/userdata.h"
#include "core/state/usermgr.h"
#include "protocol/Protocol.h"

#include <QDir>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QStandardPaths>
#include <QString>
#include <QUrl>
#include <QUuid>
#include <QVariant>

//群权限、成员变化和资料只读状态都来自群快照；页面只在回包后切换相应状态。

QVariantMap ChatBridge::groupInfo() const
{
    auto group = UserMgr::GetInstance()->GetGroup(_currentThreadId);
    if (!group)
        return {};
    return {
        {QStringLiteral("threadId"), QVariant::fromValue(group->_thread_id)},
        {QStringLiteral("name"), group->_name},
        {QStringLiteral("notice"), group->_notice},
        {QStringLiteral("icon"), group->_icon},
        {QStringLiteral("iconSource"), UserMgr::GetInstance()->GroupIconPath(group->_thread_id)},
        {QStringLiteral("owner"), group->_owner_id},
        {QStringLiteral("memberCount"), group->_member_count},
        {QStringLiteral("myRole"), group->_my_role},
        {QStringLiteral("muted"), group->_muted},
        {QStringLiteral("myNick"), group->_my_nick},
        {QStringLiteral("leftState"), group->_left_state},
        {QStringLiteral("createdAt"), QVariant::fromValue(group->_created_at)},
    };
}

QVariantList ChatBridge::groupMembers() const
{
    QVariantList list;
    auto group = UserMgr::GetInstance()->GetGroup(_currentThreadId);
    if (!group)
        return list;
    const int self = UserMgr::GetInstance()->GetUid();
    for (auto it = group->_member_map.cbegin(); it != group->_member_map.cend(); ++it) {
        const GroupMember &member = it.value();
        const QString name = !member._group_nick.isEmpty()
                                 ? member._group_nick
                                 : DisplayName(QString(), member._nick, member._name);
        list.append(QVariantMap{
            {QStringLiteral("uid"), member._uid},
            {QStringLiteral("name"), name},
            {QStringLiteral("account"), member._name},
            {QStringLiteral("icon"), member._icon},
            {QStringLiteral("role"), member._role},
            {QStringLiteral("groupNick"), member._group_nick},
            {QStringLiteral("initial"), name.isEmpty() ? QStringLiteral("?") : name.left(1)},
            {QStringLiteral("isSelf"), member._uid == self},
        });
    }
    return list;
}

//@ 候选：除自己外的全部成员，按资料页同一套显示名
QVariantList ChatBridge::mentionCandidates() const
{
    QVariantList list;
    auto group = UserMgr::GetInstance()->GetGroup(_currentThreadId);
    if (!group)
        return list;
    const int self = UserMgr::GetInstance()->GetUid();
    for (auto it = group->_member_map.cbegin(); it != group->_member_map.cend(); ++it) {
        const GroupMember &member = it.value();
        if (member._uid == self)
            continue;
        const QString name = !member._group_nick.isEmpty()
                                 ? member._group_nick
                                 : DisplayName(QString(), member._nick, member._name);
        list.append(QVariantMap{
            {QStringLiteral("uid"), member._uid},
            {QStringLiteral("name"), name},
            {QStringLiteral("icon"), member._icon},
        });
    }
    return list;
}

bool ChatBridge::canManageGroup() const
{
    auto group = UserMgr::GetInstance()->GetGroup(_currentThreadId);
    return group && group->IsAdmin();
}

bool ChatBridge::isGroupOwner() const
{
    auto group = UserMgr::GetInstance()->GetGroup(_currentThreadId);
    return group && group->IsOwner();
}

//候选人是全部好友：群只能从好友里发起，和微信一致
QVariantList ChatBridge::groupCandidates() const
{
    QVariantList list;
    auto *mgr = UserMgr::GetInstance().get();
    const int count = mgr->FriendCount();
    for (int i = 0; i < count; ++i) {
        auto info = mgr->FriendAt(i);
        if (!info)
            continue;
        const QString name = DisplayName(info->_back, info->_nick, info->_name);
        list.append(QVariantMap{
            {QStringLiteral("uid"), info->_uid},
            {QStringLiteral("name"), name},
            {QStringLiteral("account"), info->_name},
            {QStringLiteral("icon"), info->_icon},
            {QStringLiteral("initial"), name.isEmpty() ? QStringLiteral("?") : name.left(1)},
        });
    }
    return list;
}

void ChatBridge::openCreateGroup()
{
    _createGroupOpen = true;
    _createGroupBusy = false;
    _createGroupMessage.clear();
    emit createGroupChanged();
}

void ChatBridge::closeCreateGroup()
{
    //请求在途时不允许关掉，回包还要落到界面上；已经关过就不再重复发信号
    if (_createGroupBusy || !_createGroupOpen)
        return;
    _createGroupOpen = false;
    _createGroupMessage.clear();
    emit createGroupChanged();
}

void ChatBridge::createGroup(const QString &name, const QVariantList &uids)
{
    if (_createGroupBusy)
        return;
    QList<int> members;
    for (const QVariant &value : uids) {
        const int uid = value.toInt();
        if (uid > 0 && !members.contains(uid))
            members.append(uid); //追加到群成员列表。
    }
    if (members.isEmpty()) {
        _createGroupMessage = tr("至少选择一位好友");
        emit createGroupChanged();
        return;
    }
    _createGroupBusy = true;
    _createGroupMessage = tr("正在创建…");
    emit createGroupChanged();
    GroupService::GetInstance()->CreateGroup(name.trimmed(), members);
}

void ChatBridge::openGroupInfoFor(qint64 threadId)
{
    if (threadId <= 0)
        return;
    if (_currentThreadId != threadId || !isGroup())
        openGroup(threadId);
    if (_currentThreadId != threadId || !isGroup())
        return;
    navigate(ContactMode, GroupInfoPage); //留在联系人模式：左侧仍是好友/群聊列表，右侧显示群资料
    _groupMessage.clear();
    setGroupState(false, QString());
    GroupService::GetInstance()->RequestGroupInfo(threadId);
}

void ChatBridge::backToContactList()
{
    _lastContactPane = EmptyPane; //从联系人里的群资料退回联系人列表（不切到聊天）。
    navigate(ContactMode, EmptyPane);
}

void ChatBridge::openGroupInfo()
{
    if (!isGroup() || _currentThreadId <= 0)
        return;
    //已离开的群只剩历史，没有可管理的资料
    auto group = UserMgr::GetInstance()->GetGroup(_currentThreadId);
    if (group && group->_left_state != 0)
        return;
    navigate(ChatMode, GroupInfoPage);
    _groupMessage.clear();
    setGroupState(false, QString());
    GroupService::GetInstance()->RequestGroupInfo(_currentThreadId);
}

void ChatBridge::backToChat()
{
    if (_currentThreadId <= 0)
        return;
    navigate(ChatMode, ChatPage);
}

void ChatBridge::updateGroupField(const QString &action, const QString &value)
{
    //必须在有效的群会话中才允许修改群资料。
    if (!isGroup() || _currentThreadId <= 0)
        return;
    setGroupState(true, QString());
    GroupService::GetInstance()->UpdateGroup(_currentThreadId, action, value);
}

//群头像：本地居中裁成 512 见方，再走通用资源通道上传，成功后把资源名写回群资料
bool ChatBridge::updateGroupIcon(const QUrl &fileUrl)
{
    auto group = UserMgr::GetInstance()->GetGroup(_currentThreadId);
    if (!isGroup() || !group)
        return false;
    if (group->_my_role < static_cast<int>(GroupRole::Admin)) {
        emit groupIconFailed(tr("只有群主或管理员可以修改群头像"));
        return false;
    }

    QImage image(fileUrl.toLocalFile());
    if (image.isNull()) {
        emit groupIconFailed(tr("图片无法读取，请换一张试试"));
        return false;
    }
    const int side = qMin(image.width(), image.height()); //按下面的边界取值，避免读到范围之外。
    image = image.copy((image.width() - side) / 2, (image.height() - side) / 2, side, side)
                .scaled(512, 512, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    const QString cache_dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (cache_dir.isEmpty()) {
        emit groupIconFailed(tr("无法写入缓存目录"));
        return false;
    }
    const QString temp =
        QDir(cache_dir).filePath(QStringLiteral("group_icon_%1.png").arg(_currentThreadId));
    if (!image.save(temp, "PNG")) {
        emit groupIconFailed(tr("头像生成失败，请重试"));
        return false;
    }

    const QString name = FileService::GetInstance()->UploadGroupIcon(temp);
    if (name.isEmpty()) {
        emit groupIconFailed(tr("资源服务器未连接，头像上传未开始"));
        return false;
    }

    _pendingGroupIcon = name;
    _pendingGroupThread = _currentThreadId;
    _pendingGroupIconPath = temp;
    return true;
}

void ChatBridge::toggleGroupMute()
{
    auto group = UserMgr::GetInstance()->GetGroup(_currentThreadId);
    if (!group)
        return;
    updateGroupField(
        QStringLiteral("mute"), group->_muted ? QStringLiteral("0") : QStringLiteral("1"));
}

void ChatBridge::inviteGroupMembers(const QVariantList &uids)
{
    if (!isGroup() || _currentThreadId <= 0)
        return;
    QList<int> members;
    for (const QVariant &value : uids) {
        const int uid = value.toInt();
        if (uid > 0 && !members.contains(uid))
            members.append(uid); //追加到群成员列表。
    }
    if (members.isEmpty())
        return;
    setGroupState(true, QString());
    GroupService::GetInstance()->InviteMembers(_currentThreadId, members);
}

void ChatBridge::removeGroupMember(int uid)
{
    //先确认目前的状态允许这一步，再执行下面的操作。
    if (!isGroup() || _currentThreadId <= 0 || uid <= 0)
        return;
    setGroupState(true, QString());
    GroupService::GetInstance()->RemoveMember(_currentThreadId, uid);
}

void ChatBridge::setGroupAdmin(int uid, bool admin)
{
    //先确认目前的状态允许这一步，再执行下面的操作。
    if (!isGroup() || _currentThreadId <= 0 || uid <= 0)
        return;
    setGroupState(true, QString());
    GroupService::GetInstance()->SetAdmin(_currentThreadId, uid, admin);
}

void ChatBridge::leaveGroup()
{
    //只有群会话才能提交退群操作，本地历史会话不在这里删除。
    if (!isGroup() || _currentThreadId <= 0)
        return;
    setGroupState(true, QString());
    GroupService::GetInstance()->LeaveGroup(_currentThreadId);
}

void ChatBridge::dismissGroup()
{
    //将当前群的解散请求交给群业务层。
    if (!isGroup() || _currentThreadId <= 0)
        return;
    setGroupState(true, QString());
    GroupService::GetInstance()->DismissGroup(_currentThreadId);
}

void ChatBridge::clearGroupMessage()
{
    if (_groupMessage.isEmpty())
        return;
    _groupMessage.clear();
    emit groupStateChanged();
}

void ChatBridge::setGroupState(bool busy, const QString &message)
{
    _groupBusy = busy;
    //成功时不带文案，失败时保留服务端的原因
    if (!message.isEmpty())
        _groupMessage = message;
    emit groupStateChanged();
}

void ChatBridge::transferGroupOwner(int uid)
{
    //先核对当前账号仍是群主，再提交有效的成员 UID。
    if (!isGroupOwner() || _currentThreadId <= 0 || uid <= 0)
        return;
    setGroupState(true, QString());
    GroupService::GetInstance()->TransferOwner(_currentThreadId, uid);
}
