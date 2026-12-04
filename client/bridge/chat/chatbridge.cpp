#include "chatbridge.h"

#include "bridge/app/shellbridge.h"
#include "core/service/authservice.h"
#include "core/service/fileservice.h"
#include "core/service/friendservice.h"
#include "core/service/groupservice.h"
#include "core/service/profileservice.h"
#include "core/service/sessionservice.h"
#include "core/state/groupdata.h"
#include "core/state/usermgr.h"
#include "network/tcpmgr.h"
#include "protocol/Protocol.h"

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariant>

//这里把业务信号接到工作区状态。数据先写进 UserMgr，界面模型和提示随后刷新。

ChatBridge::ChatBridge(QObject *parent) : QObject(parent)
{
    _messageSearchPool.setMaxThreadCount(1);
    connect(SessionService::GetInstance().get(), &SessionService::historySyncChanged, this,
        &ChatBridge::historySyncingChanged);
    connect(AuthService::GetInstance().get(), &AuthService::accountClosureFinished, this,
        [this](int, int error, const QVariantList &groups) {
            if (error != 0)
                emit accountClosureFailed(error, groups);
        });
    _conversations = new ConversationModel(this);
    _filteredConversations = new ConversationFilterModel(this);
    _filteredConversations->setSource(_conversations); //设置预览或加载来源。
    _friends = new FriendListModel(this);
    _groups = new GroupListModel(this);
    _applies = new ApplyListModel(this);
    _messages = new MessageModel(this);
    connect(UserMgr::GetInstance().get(), &UserMgr::UserIconChanged, this,
        &ChatBridge::myProfileChanged);
    connect(
        UserMgr::GetInstance().get(), &UserMgr::GroupIconChanged, this, &ChatBridge::groupChanged);
    connect(UserMgr::GetInstance().get(), &UserMgr::FriendIconChanged, this, [this](int uid) {
        if (!isGroup() && uid == _currentUid)
            emit currentChanged();
    });
    connect(UserMgr::GetInstance().get(), &UserMgr::GroupIconChanged, this, [this](qint64 id) {
        if (isGroup() && id == _currentThreadId)
            emit currentChanged();
    });
    //群头像上传完成后再写回群资料：先本地生效，推送负责同步其他成员
    connect(FileService::GetInstance().get(), &FileService::chatResourceFinished, this,
        [this](const QString &name, const QString &) {
            if (name.isEmpty() || name != _pendingGroupIcon)
                return;
            const qint64 thread = _pendingGroupThread;
            const QString path = _pendingGroupIconPath;
            _pendingGroupIcon.clear();
            _pendingGroupIconPath.clear(); //清空文件路径。
            _pendingGroupThread = 0;
            UserMgr::GetInstance()->SetGroupIcon(thread, QUrl::fromLocalFile(path).toString());
            GroupService::GetInstance()->UpdateGroup(thread, QStringLiteral("icon"), name);
        });
    connect(FileService::GetInstance().get(), &FileService::chatResourceFailed, this,
        [this](const QString &name, const QString &uniqueId, int error) {
            qint64 thread = 0; //先给会话编号一个空值或默认状态，下面根据结果填写。
            if (!uniqueId.isEmpty() &&
                UserMgr::GetInstance()->FindMessageByUniqueId(uniqueId, &thread) &&
                thread == _currentThreadId) {
                if (error == ResourceError::FileTooLarge)
                    emit resourceNotice(tr("附件大小超过服务器限制"));
                else if (error == ResourceError::FileQuotaExceeded)
                    emit resourceNotice(tr("服务器上的个人附件空间不足"));
            }
            if (name != _pendingGroupIcon)
                return;
            const auto threadId = _pendingGroupThread;
            _pendingGroupIcon.clear();
            _pendingGroupIconPath.clear(); //清空文件路径。
            _pendingGroupThread = 0;
            if (threadId == groupInfoThreadId())
                emit groupIconFailed(tr("群头像上传失败，请重试"));
        });
    //昵称/性别/签名改完后个人资料页与侧栏显示名一起刷新
    connect(UserMgr::GetInstance().get(), &UserMgr::UserProfileChanged, this,
        &ChatBridge::myProfileChanged);
    //备注与标签只影响自己这一侧：会话列表刷新对应行，打开中的资料页与聊天标题同步跟随
    connect(UserMgr::GetInstance().get(), &UserMgr::FriendRelationChanged, this,
        [this](int uid) { refreshFriendSnapshot(uid); });
    //好友改了昵称或签名：标题、副标题与资料页一起刷新
    connect(UserMgr::GetInstance().get(), &UserMgr::FriendProfileChanged, this,
        [this](int uid) { refreshFriendSnapshot(uid); });
    //标签并集变化后筛选条重算；当前选中的标签被删空时退回"全部"
    connect(UserMgr::GetInstance().get(), &UserMgr::FriendTagsChanged, this, [this] {
        if (!_tagFilter.isEmpty() && !tagOptions().contains(_tagFilter))
            setTagFilter({}); //筛选值和列表模型一起回到「全部」。
        else
            emit tagFilterChanged();
    });
    //未读总数变化：左侧栏徽标跟着刷新
    connect(
        UserMgr::GetInstance().get(), &UserMgr::UnreadChanged, this, &ChatBridge::unreadChanged);
    //群资料或成员变化：当前会话的标题、副标题与群资料页一起刷新
    connect(
        UserMgr::GetInstance().get(), &UserMgr::GroupInfoChanged, this, [this](qint64 threadId) {
            const bool currentChat = isGroup() && threadId == _currentThreadId;
            if (currentChat)
                refreshConversation();
            if (_mode != ContactMode || _pane != GroupInfoPage || threadId != _contactGroupId)
                return;
            auto group = UserMgr::GetInstance()->GetGroup(threadId);
            if (group && group->_left_state != 0)
                backToContactList();
            else if (!currentChat)
                emit groupChanged();
        });
    connect(UserMgr::GetInstance().get(), &UserMgr::GroupListChanged, this, [this] {
        if (isGroup())
            refreshConversation();
    });
    //删好友回包：成功后从联系人列表移除，会话与历史保留；
    //删除后不能停在对方资料页上，会话页或空态二选一
    if (auto *tcp = TcpMgr::GetInstance().get()) {
        connect(tcp, &TcpMgr::sig_delete_friend_rsp, this, [this](const QJsonObject &data) {
            const int uid = data.value("uid").toInt();
            if (data.value("error").toInt(1) != 0) {
                //乐观移除失败：把这一行放回去，避免列表与服务器不一致
                if (uid > 0)
                    UserMgr::GetInstance()->RestoreFriend(uid);
                _chatNotice = tr("删除好友失败，请稍后重试");
                emit chatNoticeChanged();
                return;
            }
        });
        //发送失败且原因是关系已不存在：给一句明确提示，别让用户猜"为什么发不出去"
        connect(tcp, &TcpMgr::sig_chat_msg_failed, this, [this](const QJsonObject &data) {
            //群已解散或自己已被移出：服务端用 group_invalid 标记，消息没有落库
            if (data.value("group_invalid").toBool()) {
                _chatNotice = tr("你已不在该群，消息未发送");
                emit chatNoticeChanged();
                return;
            }
            if (data.value("error").toInt() != ErrorCodes::NotFriend)
                return;
            //顶部横条已经常驻说明原因，这里不再弹一次性提示，避免同一句话出现两次
            _notFriendUid = data.value("touid").toInt();
            if (_notFriendUid > 0)
                ProfileService::GetInstance()->requestProfile(_notFriendUid);
            emit chatBlockedChanged();
        });
    }

    auto *profileService = ProfileService::GetInstance().get();
    connect(profileService, &ProfileService::profileUpdated, this,
        [this](bool ok, const QString &message) {
            _profileSaving = false;
            _profileMessage = message;
            emit profileStateChanged();
            emit profileSaved(ok);
        });
    //备注刷新由 UserMgr::FriendRelationChanged 统一处理，这里只结束等待状态
    connect(profileService, &ProfileService::remarkUpdated, this,
        [this](bool ok, int uid, const QString &, const QStringList &, const QString &message) {
            _remarkSaving = false;
            _remarkMessage = message;
            emit remarkStateChanged();
            emit remarkSaved(ok, uid);
        });
    //3014 的资料可能比本地缓存新，界面快照与标题按它重建一次
    connect(profileService, &ProfileService::profileLoaded, this,
        [this](int uid) { refreshFriendSnapshot(uid); });
    //头像同步只影响个人资料页的一小块状态，不复用聊天列表的刷新信号
    connect(FileService::GetInstance().get(), &FileService::uploadStateChanged, this,
        &ChatBridge::avatarSyncChanged);

    auto *friendService = FriendService::GetInstance().get();
    connect(friendService, &FriendService::userFound, this,
        [this](int uid, const QString &name, const QString &nick, const QString &desc,
            const QString &icon, int, int relation) {
            if (_searchState != SearchSearching)
                return;
            //用户在等待期间改了关键词：这次结果已经过期，回到空闲让界面重新搜
            if (_searchText.trimmed() != _pendingQuery) {
                _searchState = SearchIdle;
                _searchResult.clear(); //清空搜索结果。
                emit searchResultChanged();
                emit searchStateChanged();
                return;
            }

            //结果统一留在浮层里展示，自己、已是好友都不再自动跳转
            _searchResult = {{QStringLiteral("uid"), uid}, {QStringLiteral("name"), name},
                {QStringLiteral("nick"), nick}, {QStringLiteral("icon"), icon},
                {QStringLiteral("desc"), desc}};
            _searchMessage.clear();
            //关系以服务端为准：自己的本地缓存可能还留着"好友"对象（会话要保留），
            //但对方早已单方面删除，这时必须允许重新申请
            if (uid == UserMgr::GetInstance()->GetUid()) {
                _searchState = SearchSelf;
                _searchMessage = tr("这是你自己的账号");
            } else if (relation == 1) {
                _searchState = SearchAlreadyFriend;
            } else if (relation == 2) {
                _searchState = SearchAlreadyApplied;
            } else if (relation == 3) {
                _searchState = SearchStranger;
                _searchMessage = tr("对方已向你发送好友申请，可在「新的朋友」里处理");
            } else if (relation == 4) {
                _searchState = SearchStranger;
                _searchMessage = tr("你们曾是好友，可以重新添加");
            } else if (relation == 0) {
                _searchState = SearchStranger;
            } else if (UserMgr::GetInstance()->CheckFriendById(uid)) {
                _searchState = SearchAlreadyFriend; //回包缺少关系字段时，使用本地好友与申请状态。
            } else if (UserMgr::GetInstance()->AlreadySentApply(uid)) {
                _searchState = SearchAlreadyApplied;
            } else {
                _searchState = SearchStranger;
            }
            emit searchResultChanged();
            emit searchStateChanged();
        });
    connect(friendService, &FriendService::searchFailed, this, [this](const QString &message) {
        if (_searchState != SearchSearching)
            return;
        if (_searchText.trimmed() != _pendingQuery) {
            _searchState = SearchIdle;
            _searchResult.clear(); //清空搜索结果。
            emit searchResultChanged();
            emit searchStateChanged();
            return;
        }
        _searchResult.clear(); //清空搜索结果。
        _searchState = SearchNotFound;
        _searchMessage = message;
        emit searchResultChanged();
        emit searchStateChanged();
    });

    //好友列表变化时，聊天页的过滤结果要跟着更新；没有查询词就不用算
    auto *userMgr = UserMgr::GetInstance().get();
    //在收到通知后通知联系人列表刷新索引。
    connect(userMgr, &UserMgr::FriendListChanged, this, [this] {
        refreshProfileMute(); //首次同步到单聊编号后，资料页也能使用免打扰。
        emit chatBlockedChanged(); //关系恢复（重新通过验证）后顶部的关系提示要立刻收起来
        //新好友第一次建会话：4001 之后 4002 才带回 thread_id。这里接住它，
        //否则会一直停在 thread_id=0 上，新消息只能留下最新一条预览
        if (!isGroup() && _currentUid > 0 && _currentThreadId <= 0) {
            auto info = UserMgr::GetInstance()->GetFriendById(_currentUid);
            if (info && info->_chat_thread && info->_chat_thread->_thread_id > 0) {
                _currentThreadId = info->_chat_thread->_thread_id;
                loadLatestWindow();
                _messages->setConversation(_currentThreadId, _currentKind, _currentUid);
                captureEntryUnread(_currentThreadId);
                emit currentChanged();
                refreshActiveThread();
            }
        }
    });
    connect(userMgr, &UserMgr::ThreadStateChanged, this, &ChatBridge::refreshProfileMute);
    //在收到通知后通知对应会话的窗口与预览刷新。
    connect(userMgr, &UserMgr::ConversationChanged, this, [this](qint64, int) {
        //下载完成信号发出时 UserMgr 还持有自己的锁，排到事件循环末尾再复制文件
        if (!_pending_saves.isEmpty())
            QTimer::singleShot(0, this, [this] { processPendingSaves(); });
    });
    //换账号后消息 ID 与本地目录都换了，旧的另存记录不能继续用
    connect(userMgr, &UserMgr::SessionCleared, this, [this] {
        _pending_saves.clear(); //清空等待下载完成的另存任务。
        _saved_paths.clear();
    });

    //申请回执：成功后把这条记录补进「新的朋友」，失败留在浮层里提示
    connect(friendService, &FriendService::applyFinished, this,
        [this](bool ok, const QString &message) {
            if (_applyUid <= 0)
                return;
            //用户在等待期间换了搜索对象：记录照加，但不再改别人浮层的状态
            const bool sameTarget = _searchResult.value(QStringLiteral("uid")).toInt() == _applyUid;
            if (!ok) {
                if (sameTarget)
                    setApplyState(ApplyFailed, message);
                return;
            }
            auto *mgr = UserMgr::GetInstance().get();
            mgr->AddSentApply(_applyUid, _applyName, _applyNick, _applyIcon, _applyVerify);
            if (sameTarget)
                setApplyState(ApplySent, tr("申请已发送，等待对方通过"));
            //从聊天页补的验证：顶部横条改成"等待对方通过"，不用再点一次
            if (_applyUid == _currentUid) {
                _reAddSentUid = _applyUid;
                emit chatBlockedChanged();
            }
        });

    //群服务：建群、群资料、群设置与成员操作的回包都在这里落到界面状态
    auto *groupService = GroupService::GetInstance().get();
    connect(groupService, &GroupService::mutePendingChanged, this, &ChatBridge::groupChanged);
    connect(groupService, &GroupService::createFinished, this,
        [this](bool ok, qint64 threadId, const QString &message) {
            _createGroupBusy = false;
            _createGroupMessage = message;
            emit createGroupChanged();
            if (!ok)
                return;
            _createGroupOpen = false;
            _createGroupMessage.clear();
            emit createGroupChanged();
            openGroup(threadId);
        });
    connect(groupService, &GroupService::infoLoaded, this,
        [this](bool ok, qint64 threadId, const QString &message) {
            if (_pendingOpenGroup == threadId) {
                _pendingOpenGroup = 0;
                if (ok)
                    openGroup(threadId);
            }
            if (threadId != groupInfoThreadId() || _pane != GroupInfoPage)
                return;
            if (ok)
                _groupMessage.clear();
            setGroupState(false, ok ? QString() : message);
            emit groupChanged();
        });
    connect(groupService, &GroupService::updateFinished, this,
        [this](bool ok, qint64 threadId, const QString &action, const QString &message) {
            if (action == QStringLiteral("mute")) {
                if (!ok)
                    emit muteChangeFailed(message);
                return;
            }
            if (threadId != groupInfoThreadId())
                return;
            setGroupState(false, ok ? QString() : message);
            emit groupFieldSaved(ok, action, message);
        });
    connect(groupService, &GroupService::memberOpFinished, this,
        [this](bool ok, qint64 threadId, const QString &action, const QString &message) {
            if (threadId == groupInfoThreadId())
                setGroupState(false, message);
            if (!ok || (action != "dismiss" && action != "leave"))
                return;
            //退群或解散仍保留历史。群资料随成员关系变化回到所属区域。
            UserMgr::GetInstance()->MarkGroupLeft(threadId, action == "dismiss" ? 2 : 1);
            if (_mode == ChatMode && _pane == GroupInfoPage && threadId == _currentThreadId)
                setPane(ChatPage);
        });
    connect(groupService, &GroupService::groupActivated, this, [this](qint64 threadId) {
        //被邀请后第一次拿到群：如果正停在这个群的资料页，补一次成员列表
        if (threadId == groupInfoThreadId())
            emit groupChanged();
    });
    connect(
        groupService, &GroupService::groupRemoved, this, [this](qint64 threadId, bool dismissed) {
            _chatNotice = dismissed ? tr("群聊已解散") : tr("你已被移出群聊");
            emit chatNoticeChanged();
            //保留会话与历史，只标记状态；停在这个群里时直接留在聊天页看提示
            UserMgr::GetInstance()->MarkGroupLeft(threadId, dismissed ? 2 : 1);
            if (_mode == ChatMode && _pane == GroupInfoPage && threadId == _currentThreadId)
                setPane(ChatPage);
        });

    //我自己同意了别人的申请：直接进入会话，欢迎消息就是开场白。
    //通过之后关系已恢复，"不是好友"的失败标记要一起清掉
    connect(
        SessionService::GetInstance().get(), &SessionService::friendAdded, this, [this](int uid) {
            if (_notFriendUid == uid || _reAddSentUid == uid) {
                _notFriendUid = 0; //重置对端 UID。
                _reAddSentUid = 0;
                emit chatBlockedChanged();
            }
            openChat(uid);
        });
    //别人通过我的申请：只更新列表与红点，不切页，避免打断当前操作。
    //关系恢复后要把"发送失败"的标记清掉，否则顶部横条会一直挂着
    connect(SessionService::GetInstance().get(), &SessionService::friendApproved, this,
        [this](int uid) {
            if (_notFriendUid != uid && _reAddSentUid != uid)
                return;
            _notFriendUid = 0; //重置对端 UID。
            _reAddSentUid = 0;
            emit chatBlockedChanged();
        });
}

void ChatBridge::clearChatNotice()
{
    if (_chatNotice.isEmpty())
        return;
    _chatNotice.clear();
    emit chatNoticeChanged();
}

void ChatBridge::showChatMode()
{
    //先收起联系人浮层。有已选会话时回聊天内容，没有时落空态。
    closeAddFriend();
    navigate(ChatMode, _currentThreadId > 0 || _currentUid > 0 ? ChatPage : EmptyPane);
}

void ChatBridge::showContactMode()
{
    closeAddFriend(); //恢复上次的联系人页面前，再确认当时选中的好友仍可展示。
    if (_lastContactPane == FriendInfoPage) {
        auto info = UserMgr::GetInstance()->GetFriendById(_contactProfileUid);
        if (info && info->_is_friend)
            rebuildProfile(info);
        else
            _lastContactPane = EmptyPane;
    } else if (_lastContactPane == GroupInfoPage) {
        auto group = UserMgr::GetInstance()->GetGroup(_contactGroupId);
        if (group && group->_left_state != 0) {
            _contactGroupId = 0;
            _lastContactPane = EmptyPane;
        }
    }
    navigate(ContactMode, _lastContactPane);
}

void ChatBridge::showSettings()
{
    closeAddFriend(); //设置区域回到上次停留的右侧页面。
    navigate(SettingsMode, _lastSettingsPane);
}

void ChatBridge::openMyProfile()
{
    closeAddFriend(); //直接从侧栏头像进入本人资料，不经过其他设置页面。
    navigate(SettingsMode, UserInfoPage);
}

void ChatBridge::openGeneralSettings()
{
    closeAddFriend(); //结束当前联系人搜索，再显示通用设置页。
    navigate(SettingsMode, GeneralPage);
}

//退出登录交给外壳处理：它负责切页与关闭会话，ChatBridge 只做转发
void ChatBridge::logout()
{
    //应用级退出由 ShellBridge 负责，聊天页只转交退出动作。
    if (auto *shell = ShellBridge::instance())
        shell->logout();
}

//退出登录会断开连接、清空当前账号的内存数据；未发送的附件不会保留。
//先让用户确认，避免在设置页误点一下就直接回到登录页
void ChatBridge::askLogout()
{
    if (_logoutConfirmVisible)
        return;
    _logoutConfirmVisible = true;
    emit logoutConfirmChanged();
}

void ChatBridge::confirmLogout()
{
    if (!_logoutConfirmVisible)
        return;
    _logoutConfirmVisible = false;
    emit logoutConfirmChanged();
    logout();
}

void ChatBridge::cancelLogout()
{
    if (!_logoutConfirmVisible)
        return;
    _logoutConfirmVisible = false;
    emit logoutConfirmChanged();
}

//资料页返回打开它的区域：聊天回到原会话，联系人回到列表。
void ChatBridge::backFromProfile()
{
    //资料打开方式不同，返回时要恢复对应的聊天或联系人页面。
    if (_mode == ChatMode) {
        showChatMode();
        return;
    }
    _lastContactPane = EmptyPane;
    _contactProfileUid = 0;
    navigate(ContactMode, EmptyPane);
}

//区域决定左栏与中栏，页决定右栏；两者必须属于同一区域，
//否则会出现"左边联系人、右边还在聊天"的割裂状态
void ChatBridge::navigate(int mode, int pane)
{
    const auto previousGroup = groupInfoThreadId();
    const bool mode_changed = _mode != mode;
    const bool pane_changed = _pane != pane;
    _mode = mode;
    _pane = pane;
    if (mode == SettingsMode)
        _lastSettingsPane = pane;
    refreshActiveThread();
    if (mode_changed)
        emit modeChanged();
    if (pane_changed)
        emit paneChanged();
    if (previousGroup != groupInfoThreadId())
        emit groupChanged();
}

void ChatBridge::setPane(int pane)
{
    navigate(_mode, pane); //保留一级区域；这里只改变右侧页面。
}

void ChatBridge::closeAccount(const QString &password)
{
    //将当前账号和令牌与用户输入的密码一起交给认证服务。
    auto *manager = UserMgr::GetInstance().get();
    AuthService::GetInstance()->closeAccount(manager->GetUid(), manager->GetToken(), password);
}
