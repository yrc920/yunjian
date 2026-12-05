#include "chatbridge.h"

#include "core/service/chatservice.h"
#include "core/service/groupservice.h"
#include "core/service/profileservice.h"
#include "core/service/sessionservice.h"
#include "core/state/chatdata.h"
#include "core/state/groupdata.h"
#include "core/state/userdata.h"
#include "core/state/usermgr.h"
#include "core/store/localstore.h"
#include "protocol/Protocol.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QMetaObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <QVariant>
#include <QVector>
#include <utility>

//本地消息搜索：只查本机已同步的文本，不触发网络请求。
//结果按最新在前，点击后由 openMessageResult 切会话并装载上下文

//打开会话时一起确定消息窗口、标题和未读起点。打开资料等操作不等同于正在读消息。

namespace {
//会话切换和群状态更新共用副标题，退群后显示相应的只读状态。
QString groupSubtitle(const GroupInfo &group)
{
    switch (group._left_state) {
    case 1:
        return ChatBridge::tr("已被移出群聊");
    case 2:
        return ChatBridge::tr("群聊已解散");
    case 3:
        return ChatBridge::tr("已不在该群");
    default:
        return group._member_count > 0 ? ChatBridge::tr("%1 人").arg(group._member_count)
                                       : QString();
    }
}
}

//后台查询只接收数据库路径和搜索参数，不读取正在显示的模型。
void ChatBridge::searchMessages(const QString &query, bool currentOnly)
{
    const auto generation = ++_messageSearchGeneration;
    _messageSearchPool.clear();
    _messageSearchResults.clear(); //清空历史搜索结果。
    const QString text = query.trimmed();
    //先给会话编号一个空值或默认状态，下面根据结果填写。
    const qint64 threadId = currentOnly ? _currentThreadId : 0;
    _messageSearchPending = !text.isEmpty() && (!currentOnly || threadId > 0);
    emit messageSearchChanged();
    if (!_messageSearchPending)
        return;

    const auto path = LocalStore::GetInstance()->HistoryFilePath();
    const int uid = UserMgr::GetInstance()->GetUid();
    const QPointer<ChatBridge> self(this);
    _messageSearchPool.start([self, generation, uid, path, text, threadId] {
        auto hits = LocalStore::SearchHistoryFile(path, uid, text, threadId, 100);
        QMetaObject::invokeMethod(
            qApp,
            [self, generation, uid, hits = std::move(hits)] {
                if (self && generation == self->_messageSearchGeneration &&
                    //取出本次处理用的用户 UID。
                    uid == UserMgr::GetInstance()->GetUid())
                    self->showMessageSearchResults(hits);
            },
            Qt::QueuedConnection);
    });
}

void ChatBridge::showMessageSearchResults(const QVector<MessageSearchHit> &hits)
{
    _messageSearchPending = false; //重置是否正在查找历史消息。
    auto *mgr = UserMgr::GetInstance().get();
    for (const auto &hit : hits) {
        const qint64 id = hit.message.thread_id;
        if (id <= 0)
            continue;
        QString title = mgr->ThreadTitle(id);
        if (title.isEmpty())
            title = tr("会话");
        const bool group = hit.thread_type == static_cast<int>(ThreadType::Group);
        QString sender = group ? mgr->GroupSenderName(id, hit.message.sender_id)
                               : (hit.message.sender_id == mgr->GetUid() ? tr("我") : title);
        if (sender.isEmpty())
            sender = tr("群成员");

        //合并转发在库里是快照 JSON，搜索结果不能把 JSON 当正文展示
        QString snippet = hit.message.msg_type == static_cast<int>(ChatMsgType::MergeRecord)
                              ? tr("[聊天记录]")
                              : hit.message.content;
        snippet.replace(QLatin1Char('\n'), QLatin1Char(' '));
        snippet = snippet.simplified();
        if (snippet.size() > 90)
            snippet = snippet.left(90) + QStringLiteral("…");

        QVariantMap item;
        item.insert(QStringLiteral("threadId"), id);
        item.insert(QStringLiteral("kind"), hit.thread_type);
        item.insert(QStringLiteral("peerUid"), hit.peer_uid);
        item.insert(QStringLiteral("messageId"), hit.message.server_id);
        item.insert(QStringLiteral("threadTitle"), title);
        item.insert(QStringLiteral("senderName"), sender);
        item.insert(QStringLiteral("snippet"), snippet);
        item.insert(QStringLiteral("timeText"),
            hit.message.created_at > 0 ? QDateTime::fromSecsSinceEpoch(hit.message.created_at)
                                             .toString(QStringLiteral("MM-dd HH:mm"))
                                       : QString());
        item.insert(QStringLiteral("isGroup"), group);
        _messageSearchResults.append(item); //追加到历史搜索结果。
    }
    emit messageSearchChanged();
}

bool ChatBridge::historySyncing() const
{
    return SessionService::GetInstance()->historySyncing();
}

void ChatBridge::clearMessageSearch()
{
    ++_messageSearchGeneration;
    _messageSearchPool.clear();
    if (_messageSearchResults.isEmpty() && !_messageSearchPending)
        return;
    _messageSearchPending = false; //重置是否正在查找历史消息。
    _messageSearchResults.clear(); //清空历史搜索结果。
    emit messageSearchChanged();
}

//搜索结果点击：切会话 → 按消息号装载上下文 → 让列表定位并高亮
void ChatBridge::openMessageResult(qint64 threadId, int kind, int peerUid, qint64 messageId)
{
    //先确认本次操作涉及的编号有效，再访问对应记录。
    if (threadId <= 0 || messageId <= 0)
        return;
    _openingHistory = true;
    setChatAtBottom(false);
    openThread(threadId, kind, peerUid);
    if (_currentThreadId == threadId) {
        bool found = _messages->rowForMessage(messageId) >= 0;
        if (!found) {
            bool hasOlder = false;
            bool hasNewer = false;
            found =
                ChatService::GetInstance()->OpenWindowAt(threadId, messageId, hasOlder, hasNewer);
            if (found) {
                _hasOlderMessages = hasOlder;
                _hasNewerMessages = hasNewer;
                _messages->reload();
                emit historyChanged(); //通知时间线更新翻页入口。
            }
        }
        if (found) {
            _scrollToMessageId = messageId;
            emit scrollToMessageChanged();
        }
    }
    _openingHistory = false;
    refreshActiveThread();
}

int ChatBridge::messageRow(qint64 messageId) const
{
    //将目标消息号换成当前可见窗口里的行号；没有对应行返回 -1。
    return _messages ? _messages->rowForMessage(messageId) : -1;
}

void ChatBridge::clearScrollToMessage()
{
    if (_scrollToMessageId == 0)
        return;
    _scrollToMessageId = 0; //重置消息标识。
    emit scrollToMessageChanged();
}

//角标只统计会打扰人的会话：免打扰的群不计入，会话行仍自己显示小圆点
int ChatBridge::unreadTotal() const
{
    return UserMgr::GetInstance()->UnreadBadgeTotal();
}

QString ChatBridge::currentIcon() const
{
    auto mgr = UserMgr::GetInstance(); //群头像和私聊联系人头像从不同索引查找。
    if (isGroup())
        return mgr->GroupIconPath(_currentThreadId);
    auto info = mgr->GetFriendById(_currentUid);
    return info ? info->_icon : QString();
}

void ChatBridge::clearConversation()
{
    clearEntryDivider();
    if (_currentThreadId <= 0 && _currentUid <= 0)
        return;
    _currentThreadId = 0; //重置当前会话编号。
    _currentUid = 0; //重置当前对端 UID。
    _currentName.clear();
    _currentSubtitle.clear();
    _messages->setConversation(0, _currentKind, 0);
    if (_mode == ChatMode)
        setPane(EmptyPane);
    emit currentChanged();
    emit groupChanged();
    emit chatBlockedChanged();
}

//隐藏当前会话时收起右侧视图，消息和草稿仍可在下次打开时恢复。
void ChatBridge::hideThread(qint64 threadId)
{
    if (threadId <= 0)
        return;
    UserMgr::GetInstance()->SetThreadVisibility(threadId, ThreadVisibility::Hidden);
    if (_currentThreadId == threadId)
        clearConversation();
}

//保存确认目标，列表重排或切换选择时仍删除原先的会话。
void ChatBridge::askDeleteConversation(qint64 threadId, const QString &title)
{
    if (threadId <= 0)
        return;
    _deleteConversationId = threadId;
    _deleteConversationTitle = title.isEmpty() ? tr("这个会话") : title;
    emit conversationDeleteChanged();
}

//删除会话同时移出本机列表并清除本机聊天记录。
void ChatBridge::confirmDeleteConversation()
{
    const qint64 threadId = _deleteConversationId;
    if (threadId <= 0)
        return;

    cancelDeleteConversation();
    auto *mgr = UserMgr::GetInstance().get();
    mgr->SetThreadVisibility(threadId, ThreadVisibility::Removed);
    mgr->ClearThreadHistory(threadId);
    if (_currentThreadId == threadId)
        clearConversation();
}

void ChatBridge::cancelDeleteConversation()
{
    if (_deleteConversationId <= 0)
        return;
    _deleteConversationId = 0;
    _deleteConversationTitle.clear();
    emit conversationDeleteChanged();
}

//本机会话整理：只改当前账号的本地库，不通知服务端
void ChatBridge::setThreadPinned(qint64 threadId, bool pinned)
{
    //会话的置顶只写本机状态，不发群设置请求。
    UserMgr::GetInstance()->SetThreadPinned(threadId, pinned);
}

void ChatBridge::toggleThreadMute(qint64 threadId)
{
    if (threadId <= 0)
        return;
    auto *mgr = UserMgr::GetInstance().get();
    const auto group = mgr->GetGroup(threadId);
    if (!group) {
        mgr->SetThreadMuted(threadId, !mgr->ThreadMuted(threadId));
        return;
    }
    if (group->_left_state != 0 || threadMutePending(threadId))
        return;
    if (!SessionService::GetInstance()->isReady()) {
        emit muteChangeFailed(tr("连接恢复后，再更改群消息免打扰。"));
        return;
    }
    //群设置用服务端回包更新，单聊仅保存于本机。
    GroupService::GetInstance()->SetMuted(threadId, !group->_muted);
}

bool ChatBridge::threadMutePending(qint64 threadId) const
{
    return GroupService::GetInstance()->IsMutePending(threadId);
}

bool ChatBridge::threadMuted(qint64 threadId) const
{
    return UserMgr::GetInstance()->ThreadMuted(threadId);
}

void ChatBridge::markThreadUnread(qint64 threadId)
{
    //由本机标记这一会话未读，之后读到最新时再清除。
    UserMgr::GetInstance()->MarkThreadUnread(threadId);
}

void ChatBridge::clearAllHistory()
{
    UserMgr::GetInstance()->ClearAllHistory();
    loadLatestMessages();
    _chatNotice = tr("本地聊天记录已清除");
    emit chatNoticeChanged();
}

void ChatBridge::openChat(int uid)
{
    auto info = UserMgr::GetInstance()->GetFriendById(uid);
    if (!info)
        return;
    _pendingOpenGroup = 0; //用户已选择单聊，旧的群资料回包不再切换会话。

    //已经停在这个会话上：只补拉资料与已读，不重置消息模型——
    //重置会把滚动位置打回第一条，长会话里非常难受
    if (uid == _currentUid && _currentKind == static_cast<int>(ThreadType::Private)) {
        showChatMode();
        ProfileService::GetInstance()->requestProfile(uid);
        return;
    }

    closeAddFriend();
    setChatAtBottom(false);

    _currentKind = static_cast<int>(ThreadType::Private);
    _currentUid = uid;
    _currentThreadId = info->_chat_thread ? info->_chat_thread->_thread_id : 0;
    ChatService::GetInstance()->ensurePrivateChat(uid);
    //标题与列表共用同一条显示名规则：备注 > 昵称 > 用户名
    _currentName = DisplayName(info->_back, info->_nick, info->_name);
    _currentSubtitle = info->_desc;
    //好友可能刚改过签名，打开会话时拉一次最新资料；失败继续用本地缓存
    ProfileService::GetInstance()->requestProfile(uid);

    //先从本地库装最近一页：切进去立刻有内容，网络只负责补增量。
    //这条会话本地没有消息时窗口为空，等 4005 回来再填
    loadLatestWindow();

    //消息模型切到这条会话，随后触发的 countChanged 会让界面滚到底
    _messages->setConversation(_currentThreadId, _currentKind, uid);
    captureEntryUnread(_currentThreadId); //未读还在的时候先记下起点，后面进入会话会把它清零
    emit currentChanged();
    emit groupChanged();
    emit chatBlockedChanged();

    navigate(ChatMode, ChatPage);
    //从联系人或搜索明确打开时，恢复会话列表入口。
    UserMgr::GetInstance()->SetThreadVisibility(_currentThreadId, ThreadVisibility::Visible);
    SessionService::GetInstance()->syncHistory(_currentThreadId, true);
}

//打开群聊：thread_id 由会话行或建群回包给出。群资料还没到就先拉一次，
//回来后在 infoLoaded 里补打开，避免把用户丢在空态
void ChatBridge::openGroup(qint64 threadId)
{
    if (threadId <= 0)
        return;
    auto group = UserMgr::GetInstance()->GetGroup(threadId);
    if (!group) {
        _pendingOpenGroup = threadId;
        GroupService::GetInstance()->RequestGroupInfo(threadId);
        return;
    }
    _pendingOpenGroup = 0;
    //明确打开聊天时恢复列表入口，包括仍保留在当前窗口里的会话。
    UserMgr::GetInstance()->SetThreadVisibility(threadId, ThreadVisibility::Visible);
    if (threadId == _currentThreadId && _currentKind == static_cast<int>(ThreadType::Group)) {
        showChatMode();
        return;
    }

    closeAddFriend();
    setChatAtBottom(false);
    _currentKind = static_cast<int>(ThreadType::Group);
    _currentUid = 0; //重置当前对端 UID。
    _currentThreadId = threadId;
    _currentName = group->_name;
    _currentSubtitle = groupSubtitle(*group);

    loadLatestWindow();
    _messages->setConversation(threadId, _currentKind, 0);
    captureEntryUnread(threadId);
    emit currentChanged();
    emit groupChanged();
    emit chatBlockedChanged();

    navigate(ChatMode, ChatPage);
    SessionService::GetInstance()->syncHistory(_currentThreadId, true);

    //成员列表用于气泡名字与 @ 候选；没拉过就补一次
    if (group->_member_map.isEmpty())
        GroupService::GetInstance()->RequestGroupInfo(threadId);
}

//系统通知点击：回到通知指向的会话。私聊优先走 peer，避免通知里只有 thread_id
void ChatBridge::openThread(qint64 threadId, int kind, int peerUid)
{
    if (kind == static_cast<int>(ThreadType::Group)) {
        if (threadId > 0)
            openGroup(threadId);
        return;
    }
    if (peerUid > 0) {
        openChat(peerUid);
        return;
    }
    if (threadId > 0) {
        const int uid = UserMgr::GetInstance()->FriendIdByThread(threadId);
        if (uid > 0)
            openChat(uid);
    }
}

void ChatBridge::loadLatestWindow()
{
    _hasOlderMessages = ChatService::GetInstance()->OpenWindow(_currentThreadId);
    _hasNewerMessages = false;
    emit historyChanged(); //通知时间线更新翻页入口。
}

void ChatBridge::loadLatestMessages()
{
    //用最近一页替换正在浏览的历史，再通知界面定位到末尾。
    if (!_hasNewerMessages)
        return;
    loadLatestWindow();
    _messages->reload();
}

void ChatBridge::loadHistoryPage(bool older)
{
    bool &hasMore = older ? _hasOlderMessages : _hasNewerMessages;
    if (_currentThreadId <= 0 || !hasMore)
        return;
    //取出本次处理用的是否还有一页消息。
    hasMore = ChatService::GetInstance()->LoadWindowPage(_currentThreadId, older);
    emit historyChanged(); //通知时间线更新翻页入口。
}

ConversationRef ChatBridge::currentConversation() const
{
    ConversationRef conv;
    conv._thread_id = _currentThreadId;
    conv._kind = static_cast<ThreadType>(_currentKind);
    conv._peer_uid = _currentKind == static_cast<int>(ThreadType::Private) ? _currentUid : 0;
    return conv;
}

bool ChatBridge::isGroup() const
{
    return _currentKind == static_cast<int>(ThreadType::Group); //判断群资料。
}

void ChatBridge::refreshConversation()
{
    if (isGroup()) {
        auto group = UserMgr::GetInstance()->GetGroup(_currentThreadId);
        if (!group)
            return;
        _currentName = group->_name;
        _currentSubtitle = groupSubtitle(*group);
    } else {
        auto info = UserMgr::GetInstance()->GetFriendById(_currentUid);
        if (!info)
            return;
        _currentName = DisplayName(info->_back, info->_nick, info->_name);
        _currentSubtitle = info->_desc;
    }
    emit currentChanged();
    emit groupChanged();
    emit chatBlockedChanged();
}

//当前是否真的在看某个会话：窗口在前台、停在会话页、列表在底部，三者同时成立才算。
//只看 mode/pane 会把"切到浏览器"和"上翻历史"都当成已读，用户就会漏消息
//窗口在前台、右侧打开聊天并贴近最新消息时，才把它交给已读逻辑。
void ChatBridge::refreshActiveThread()
{
    const bool viewing = _windowActive && _chatAtBottom && !_openingHistory && !_hasNewerMessages &&
                         _mode == ChatMode && _pane == ChatPage && _currentThreadId > 0;
    auto *mgr = UserMgr::GetInstance().get();
    mgr->SetActiveThread(viewing ? _currentThreadId : 0);
    if (viewing)
        ChatService::GetInstance()->MarkSessionRead(_currentThreadId);
}

void ChatBridge::setWindowActive(bool active)
{
    //前后台切换后重新判断当前消息可否标为已读。
    if (_windowActive == active)
        return;
    _windowActive = active;
    refreshActiveThread();
    if (active && _mode == ChatMode && _pane == ChatPage && _currentThreadId > 0)
        SessionService::GetInstance()->syncHistory(_currentThreadId);
}

void ChatBridge::setChatAtBottom(bool atBottom)
{
    //滚动位置变化只更新当前会话的阅读条件。
    if (_chatAtBottom == atBottom)
        return;
    _chatAtBottom = atBottom;
    refreshActiveThread();
}

void ChatBridge::reportVisibleMessage(qint64 messageId)
{
    if (messageId > 0 && _windowActive && _chatAtBottom)
        ChatService::GetInstance()->MarkSessionRead(_currentThreadId, messageId);
}

void ChatBridge::clearEntryDivider()
{
    if (_entryDividerId == 0)
        return;
    _entryDividerId = 0;
    emit entryDividerChanged();
}

void ChatBridge::captureEntryUnread(qint64 thread_id)
{
    auto *manager = UserMgr::GetInstance().get();
    const auto thread = manager->ThreadData(thread_id);
    qint64 divider = 0;
    if (thread && manager->ThreadUnread(thread_id) > 0) {
        divider = thread->_first_unread_id;
        if (divider > 0 && _messages->rowForMessage(divider) < 0 && !_openingHistory) {
            bool older = false;
            bool newer = false;
            if (ChatService::GetInstance()->OpenWindowAt(thread_id, divider, older, newer)) {
                _hasOlderMessages = older;
                _hasNewerMessages = newer;
                _messages->reload();
                emit historyChanged(); //通知时间线更新翻页入口。
            }
        }
    }
    if (_entryDividerId != divider) {
        _entryDividerId = divider;
        emit entryDividerChanged();
    }
}
