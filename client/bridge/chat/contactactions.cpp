#include "chatbridge.h"

#include "core/service/fileservice.h"
#include "core/service/friendservice.h"
#include "core/service/profileservice.h"
#include "core/service/sessionservice.h"
#include "core/state/userdata.h"
#include "core/state/usermgr.h"

#include <memory>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariant>

//联系人页负责搜索、申请与资料操作。从聊天内补发申请时，保留正在看的会话。

//编辑了关键词就不能继续展示上一词的搜索结果。
void ChatBridge::setSearchText(const QString &text)
{
    if (_searchText == text)
        return;

    _searchText = text;
    emit searchTextChanged();

    if (text.trimmed().isEmpty()) {
        clearSearch();
    } else if (_searchState != SearchSearching) {
        _searchResult.clear(); //清空搜索结果。
        _searchMessage.clear();
        _searchState = SearchIdle;
        setApplyState(ApplyIdle);
        emit searchResultChanged();
        emit searchStateChanged();
    }
}

void ChatBridge::search()
{
    const QString text = _searchText.trimmed();
    if (text.isEmpty() || _searchState == SearchSearching)
        return;
    if (!SessionService::GetInstance()->isReady()) {
        _searchResult.clear(); //清空搜索结果。
        _searchState = SearchNotFound;
        _searchMessage = tr("聊天服务尚未连接，请稍后再试");
        emit searchResultChanged();
        emit searchStateChanged();
        return;
    }

    //先切到「搜索中」，界面据此禁用重复回车；旧结果同时清掉，避免闪一下上一个人
    _pendingQuery = text;
    _searchResult.clear(); //清空搜索结果。
    _searchState = SearchSearching;
    _searchMessage.clear();
    setApplyState(ApplyIdle);
    emit searchResultChanged();
    emit searchStateChanged();

    if (!FriendService::GetInstance()->searchUser(text)) {
        _searchState = SearchNotFound;
        _searchMessage = tr("上一次搜索尚未结束，请稍后重试");
        emit searchStateChanged();
    }
}

void ChatBridge::clearSearch()
{
    if (_searchState == SearchIdle && _searchResult.isEmpty() && _searchText.isEmpty())
        return;

    _searchText.clear(); //清空搜索词。
    _searchResult.clear(); //清空搜索结果。
    _searchMessage.clear();
    _pendingQuery.clear(); //清空搜索词。
    _searchState = SearchIdle;
    setApplyState(ApplyIdle);
    emit searchTextChanged();
    emit searchResultChanged();
    emit searchStateChanged();
}

//打开加好友浮层；从聊天页过来时先落到联系人，右侧仍显示「新的朋友」
void ChatBridge::openAddFriend()
{
    if (_mode != ContactMode) {
        navigate(ContactMode, ApplyFriendPage);
    }
    if (_addFriendOpen)
        return;
    setApplyState(ApplyIdle);
    _addFriendOpen = true;
    emit addFriendOpenChanged();
}

//关闭浮层时把查询、结果和状态一起复位，下次打开从引导文案开始
void ChatBridge::closeAddFriend()
{
    const bool wasOpen = _addFriendOpen;
    _addFriendOpen = false;
    clearSearch();
    if (wasOpen)
        emit addFriendOpenChanged();
}

void ChatBridge::applyTo(int uid, const QString &name, const QString &nick, const QString &icon,
    const QString &verify, const QString &remark, const QStringList &tags)
{
    if (uid <= 0)
        return;
    const auto target = UserMgr::GetInstance()->GetFriendById(uid);
    if (target && target->isAccountClosed()) {
        setApplyState(ApplyFailed, tr("对方账号已注销，无法发送好友申请"));
        return;
    }
    if (!SessionService::GetInstance()->isReady()) {
        setApplyState(ApplyFailed, tr("聊天服务尚未连接，请稍后再试"));
        return;
    }

    //先交给协议层，确认真的发出去了再记下目标；失败时不覆盖上一次在途申请
    if (!FriendService::GetInstance()->applyFriend(uid, verify, remark, tags)) {
        setApplyState(ApplyFailed, tr("上一次申请还在发送，请稍候"));
        return;
    }

    _applyUid = uid;
    _applyName = name;
    _applyNick = nick;
    _applyIcon = icon;
    _applyVerify = verify;
    _applyRemark = remark;
    _applyTags = tags;
    setApplyState(ApplySending, tr("正在发送申请…"));
}

void ChatBridge::retryApply()
{
    //上一次根本没发出去：回到普通状态，让「添加到通讯录」重新走表单
    if (_applyUid <= 0) {
        setApplyState(ApplyIdle);
        return;
    }
    applyTo(_applyUid, _applyName, _applyNick, _applyIcon, _applyVerify, _applyRemark, _applyTags);
}

void ChatBridge::setApplyState(int state, const QString &message)
{
    if (_applyState == state && _applyMessage == message)
        return;
    _applyState = state;
    _applyMessage = message;
    emit applyStateChanged();
}

void ChatBridge::authApply(int uid, const QString &remark, const QStringList &tags)
{
    //确认通过时提交申请人、自己的备注和标签。
    FriendService::GetInstance()->authFriend(uid, remark, tags);
}

void ChatBridge::saveMyProfile(const QString &nick, int sex, const QString &desc)
{
    if (_profileSaving)
        return;
    if (!SessionService::GetInstance()->isReady()) {
        _profileMessage = tr("聊天服务尚未连接，请稍后再试");
        emit profileStateChanged();
        return;
    }
    //昵称与签名去掉首尾空白；签名内部允许换行，原样保留
    if (!ProfileService::GetInstance()->updateProfile(nick.trimmed(), sex, desc.trimmed())) {
        _profileMessage = tr("上一次保存还在进行，请稍候");
        emit profileStateChanged();
        return;
    }
    _profileSaving = true;
    _profileMessage.clear();
    emit profileStateChanged();
}

void ChatBridge::saveFriendRemark(int uid, const QString &remark, const QStringList &tags)
{
    if (uid <= 0 || _remarkSaving)
        return;
    if (!SessionService::GetInstance()->isReady()) {
        _remarkMessage = tr("聊天服务尚未连接，请稍后再试");
        emit remarkStateChanged();
        return;
    }
    //空备注表示清除；标签提交的是编辑后的完整集合，空数组表示清空分组
    if (!ProfileService::GetInstance()->updateFriendRelation(uid, remark.trimmed(), tags)) {
        _remarkMessage = tr("上一次保存还在进行，请稍候");
        emit remarkStateChanged();
        return;
    }
    _remarkSaving = true;
    _remarkMessage.clear();
    emit remarkStateChanged();
}

QStringList ChatBridge::tagOptions() const
{
    return UserMgr::GetInstance()->AllTags();
}

void ChatBridge::setTagFilter(const QString &tag)
{
    const QString next = tag.trimmed();
    if (_tagFilter == next)
        return;
    _tagFilter = next;
    _friends->setTagFilter(_tagFilter);
    emit tagFilterChanged();
}

void ChatBridge::clearTagFilter()
{
    setTagFilter(QString()); //空标签是“全部联系人”，通过同一个筛选入口清除条件。
}

//单聊顶部的常驻提示：我删了对方、被对方删除后发送失败、验证已经发出。
//三种情况都要给同一位置的一致文案，用户不需要猜"为什么发不出去"
QString ChatBridge::chatBlockedText() const
{
    if (isGroup()) {
        //群聊被移出或解散后历史仍然可读，只是发不出去；横条负责说明原因
        auto group = UserMgr::GetInstance()->GetGroup(_currentThreadId);
        if (group && group->_left_state == 1)
            return tr("你已被移出群聊，只能查看历史消息");
        if (group && group->_left_state == 2)
            return tr("群聊已解散，只能查看历史消息");
        if (group && group->_left_state == 3)
            return tr("你已不在这个群里，只能查看历史消息");
        return {};
    }
    if (_currentUid <= 0)
        return {};
    auto info = UserMgr::GetInstance()->GetFriendById(_currentUid);
    if (info && info->isAccountClosed())
        return tr("对方账号已注销，只能查看历史消息");
    const bool sent = _reAddSentUid == _currentUid;
    if (info && !info->_is_friend)
        return sent ? tr("朋友验证已发送，等待对方通过")
                    : tr("你已删除对方，发送朋友验证后可继续聊天");
    if (_notFriendUid == _currentUid)
        return sent ? tr("朋友验证已发送，等待对方通过") : tr("对方还不是你的好友，消息未发送");
    return {};
}

bool ChatBridge::chatPeerClosed() const
{
    //只有单聊才需要判断对端账号是否注销。
    if (isGroup() || _currentUid <= 0)
        return false;
    const auto info = UserMgr::GetInstance()->GetFriendById(_currentUid);
    return info && info->isAccountClosed();
}

bool ChatBridge::chatCanRequestFriend() const
{
    //已经申请过或当前没有单聊对端时，不再展示补发验证入口。
    if (isGroup() || _currentUid <= 0 || _reAddSentUid == _currentUid)
        return false;
    const auto info = UserMgr::GetInstance()->GetFriendById(_currentUid);
    return info && !info->isAccountClosed() && (!info->_is_friend || _notFriendUid == _currentUid);
}

//不离开当前聊天，直接补一条验证：弹层收集一句话，这里负责按当前会话对象发出去。
//从聊天页补发申请时，保留当前会话和输入上下文。
void ChatBridge::sendReAdd(const QString &text)
{
    if (!chatCanRequestFriend())
        return;
    auto info = UserMgr::GetInstance()->GetFriendById(_currentUid);
    if (!info)
        return;
    applyTo(_currentUid, DisplayName(info->_back, info->_nick, info->_name), info->_nick,
        info->_icon, text, QString(), QStringList());
}

void ChatBridge::clearProfileMessages()
{
    if (_profileMessage.isEmpty() && _remarkMessage.isEmpty())
        return;
    _profileMessage.clear();
    _remarkMessage.clear();
    emit profileStateChanged();
    emit remarkStateChanged();
}

QString ChatBridge::myIcon() const
{
    return UserMgr::GetInstance()->GetIcon();
}

bool ChatBridge::avatarUploading() const
{
    return FileService::GetInstance()->IsUploading(); //控制进度条显隐
}

bool ChatBridge::avatarUploadPaused() const
{
    return FileService::GetInstance()->IsPaused(); //控制按钮文案
}

int ChatBridge::avatarProgress() const
{
    return FileService::GetInstance()->Progress(); //0..100
}

QString ChatBridge::avatarMessage() const
{
    return FileService::GetInstance()->Message(); //“正在同步/暂停/失败”提示
}

void ChatBridge::toggleAvatarUpload()
{
    FileService::GetInstance()->ToggleUploadPaused(); //暂停与继续共用
}

QVariantMap ChatBridge::myProfile() const
{
    auto info = UserMgr::GetInstance()->GetUserInfo();
    if (!info)
        return {};
    return {{QStringLiteral("uid"), info->_uid}, {QStringLiteral("name"), info->_name},
        {QStringLiteral("nick"), info->_nick}, {QStringLiteral("desc"), info->_desc},
        {QStringLiteral("icon"), myIcon()}, {QStringLiteral("sex"), info->_sex}};
}

QString ChatBridge::myName() const
{
    auto info = UserMgr::GetInstance()->GetUserInfo();
    if (!info)
        return {};

    return info->_nick.isEmpty() ? info->_name : info->_nick; //昵称优先，没有昵称才退回用户名
}

QString ChatBridge::myUserName() const
{
    //直接取账号用户名，不用把显示昵称填进身份字段。
    auto info = UserMgr::GetInstance()->GetUserInfo();
    return info ? info->_name : QString();
}

void ChatBridge::deleteFriend(int uid)
{
    if (uid <= 0)
        uid = _profile.value(QStringLiteral("uid")).toInt();
    if (uid <= 0)
        return;
    //先本地移除再发请求：确认后联系人列表立刻少一个人，不用等回包；
    //失败时由回包处理把这一行恢复
    UserMgr::GetInstance()->RemoveFriend(uid);
    FriendService::GetInstance()->deleteFriend(uid);
    //右栏正停在被删好友的资料上时退回联系人占位，避免左边已没有这个人、右边还留着旧页面
    if (_pane == FriendInfoPage && _profile.value(QStringLiteral("uid")).toInt() == uid) {
        backFromProfile();
    }
}

//打开确认：名字优先取备注，其次昵称，最后用户名
void ChatBridge::askDeleteFriend(int uid)
{
    if (uid <= 0)
        uid = _profile.value(QStringLiteral("uid")).toInt();
    auto info = UserMgr::GetInstance()->GetFriendById(uid);
    if (!info)
        return;

    _deleteTargetUid = uid;
    _deleteTargetName = DisplayName(info->_back, info->_nick, info->_name);
    _deleteConfirmVisible = true;
    emit deleteConfirmChanged();
}

//确认以弹层打开时保存的 UID 为准，不随当前选中人而改变。
void ChatBridge::confirmDeleteFriend()
{
    const int uid = _deleteTargetUid;
    _deleteConfirmVisible = false;
    _deleteTargetUid = 0;
    _deleteTargetName.clear();
    emit deleteConfirmChanged();
    deleteFriend(uid);
}

void ChatBridge::cancelDeleteFriend()
{
    _deleteConfirmVisible = false;
    _deleteTargetUid = 0;
    _deleteTargetName.clear();
    emit deleteConfirmChanged();
}

void ChatBridge::openProfile(int uid)
{
    auto info = UserMgr::GetInstance()->GetFriendById(uid);
    if (!info)
        return;

    _contactProfileUid = uid; //联系人列表、空态等入口：返回时回联系人区域
    closeAddFriend();
    rebuildProfile(info);
    ProfileService::GetInstance()->requestProfile(uid); //资料页同样拉一次最新昵称与签名

    _lastContactPane = FriendInfoPage;
    navigate(ContactMode, FriendInfoPage);
}

//聊天内查看资料保留会话列表，也不覆盖通讯录上次选中的人。
void ChatBridge::openProfileFromChat(int uid)
{
    if (_mode != ChatMode || uid != _currentUid || isGroup())
        return;
    auto info = UserMgr::GetInstance()->GetFriendById(uid);
    if (!info)
        return;
    rebuildProfile(info);
    navigate(ChatMode, FriendInfoPage);
    ProfileService::GetInstance()->requestProfile(uid);
}

//按当前数据重建资料页快照；字段缺失时 QML 侧有兜底
void ChatBridge::rebuildProfile(const std::shared_ptr<FriendInfo> &info)
{
    if (!info)
        return;

    const QString display = DisplayName(info->_back, info->_nick, info->_name);
    _profile = {
        {QStringLiteral("uid"), info->_uid},
        {QStringLiteral("name"), info->isAccountClosed() ? QString() : info->_name},
        {QStringLiteral("icon"), info->_icon},
        {QStringLiteral("nick"), info->_nick},
        {QStringLiteral("remark"), info->_back},
        {QStringLiteral("desc"), info->_desc},
        {QStringLiteral("sex"), info->_sex},
        {QStringLiteral("tags"), QVariant::fromValue(info->_tags)},
        {QStringLiteral("friend"), info->_is_friend},
        {QStringLiteral("accountClosed"), info->isAccountClosed()},
        {QStringLiteral("threadId"), info->_chat_thread->_thread_id},
        {QStringLiteral("muted"), info->_chat_thread->_muted},
        {QStringLiteral("displayName"), display},
        {QStringLiteral("initial"), display.isEmpty() ? QStringLiteral("?") : display.left(1)},
    };
    emit profileChanged();
}

void ChatBridge::refreshProfileMute()
{
    if (_pane != FriendInfoPage)
        return;
    auto *mgr = UserMgr::GetInstance().get();
    const auto threadId = mgr->ThreadId(_profile.value(QStringLiteral("uid")).toInt());
    const bool muted = mgr->ThreadMuted(threadId);
    if (_profile.value(QStringLiteral("threadId")).toLongLong() == threadId &&
        _profile.value(QStringLiteral("muted")).toBool() == muted)
        return;

    _profile.insert(QStringLiteral("threadId"), threadId);
    _profile.insert(QStringLiteral("muted"), muted);
    emit profileChanged();
}

//好友关系侧数据变化：会话标题、副标题与资料页快照都要跟着更新
void ChatBridge::refreshFriendSnapshot(int uid)
{
    auto info = UserMgr::GetInstance()->GetFriendById(uid);
    if (!info)
        return;

    if (!isGroup() && _currentUid == uid) {
        _currentName = DisplayName(info->_back, info->_nick, info->_name);
        _currentSubtitle = info->_desc;
        emit currentChanged();
        emit chatBlockedChanged();
    }
    if (_pane == FriendInfoPage && _profile.value(QStringLiteral("uid")).toInt() == uid)
        rebuildProfile(info);
}

void ChatBridge::openApplyList()
{
    closeAddFriend(); //切到申请列表前关闭添加朋友浮层。
    _lastContactPane = ApplyFriendPage;
    navigate(ContactMode, ApplyFriendPage);
}

//群资料页：从聊天标题进入，进页先保证成员列表是最新的
void ChatBridge::clearContactSelection()
{
    //只清联系人区域的选中项；聊天选中的会话由聊天区管理。
    if (_mode != ContactMode)
        return;
    _lastContactPane = EmptyPane;
    navigate(ContactMode, EmptyPane);
    _contactGroupId = 0;
}
