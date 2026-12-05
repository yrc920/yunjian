#include "chatdata.h"
#include "core/log.h"
#include "core/store/localstore.h"
#include "protocol/Protocol.h"
#include "userdata.h"
#include "usermgr.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <QDateTime>
#include <QLoggingCategory>
#include <QSet>
#include <QString>
#include <QVector>
#include <utility>
#include <vector>

//同一个会话有消息窗口和列表预览两个用途。浏览较早记录时，新消息仍可更新预览。

namespace {
//内存消息转成库行：只存事实。本地路径、缩略图地址、传输进度都能从资源名推导，
//存进库反而会在换机器或移动目录后变成脏数据
StoredMessage storedFromMessage(const std::shared_ptr<TextChatData> &message, qint64 thread_id)
{
    StoredMessage stored;
    if (!message)
        return stored;
    stored.server_id = message->_message_id;
    //合成键只用于内存去重，不写进库：库里空的客户端消息号就是空的
    stored.client_msg_id =
        message->_msg_id.startsWith(QLatin1String("srv:")) ? QString() : message->_msg_id;
    stored.thread_id = thread_id;
    stored.sender_id = message->_from_uid;
    stored.recv_id = message->_to_uid;
    stored.msg_type = static_cast<int>(message->_msg_type);
    stored.content = message->_msg_content;
    stored.mentions = message->_mentions.join(QLatin1Char(',')); //提及名单按协议使用逗号分隔的 UID。
    stored.created_at = message->_time;
    stored.status = static_cast<int>(message->_status);
    stored.is_read = message->_status == ChatMessageStatus::Read;
    stored.recalled = message->_recalled;
    stored.recalled_text = message->_recalled_text;
    stored.resource_name = message->_resource_name;
    stored.resource_md5 = message->_resource_md5;
    stored.resource_ready = message->_resource_ready;
    stored.file_name = message->_file_name;
    stored.file_size = message->_file_size;
    stored.thumb_name = message->_thumb_name;
    return stored;
}
}

//对端已读：只处理自己发的、已经有服务端消息号的那些，回执没回来的不参与。
//群聊不做逐条已读，这条路径只服务单聊
bool UserMgr::MarkMessagesReadTo(qint64 thread_id, qint64 last_read_id)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    const int peer_uid = FriendIdByThread(thread_id);
    auto info = _friend_map.value(peer_uid);
    if (!info || last_read_id <= info->_chat_thread->_peer_read_id || !_user_info)
        return false;

    auto &thread = *info->_chat_thread;
    thread._peer_read_id = last_read_id;
    const int self_uid = _user_info->_uid;
    LocalStore::GetInstance()->MarkReadTo(thread_id, self_uid, last_read_id);

    bool changed = false;
    for (const auto &msg : thread._chat_msgs) {
        if (!msg || msg->_from_uid != self_uid || msg->_message_id <= 0 ||
            msg->_message_id > last_read_id || msg->_status == ChatMessageStatus::Read ||
            !msg->_resource_ready)
            continue;
        msg->_status = ChatMessageStatus::Read;
        changed = true;
    }
    if (changed)
        emit ConversationChanged(thread_id, peer_uid);
    return changed;
}

//撤回：正文与资源一起清掉，只留一条可渲染的提示，避免旧图片还留在界面或磁盘上被点开。
//消息号全局唯一，先找单聊再找群聊，调用方不需要知道会话类型
bool UserMgr::MarkMessageRecalled(qint64 message_id)
{
    if (message_id <= 0)
        return false;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    const int self_uid = _user_info ? _user_info->_uid : 0;
    QString recalled_text;
    auto recall = [&](const std::shared_ptr<ChatThreadData> &thread, int peer) {
        if (!thread)
            return false;
        for (const auto &msg : thread->_chat_msgs) {
            if (!msg || msg->_message_id != message_id || msg->_recalled)
                continue;
            msg->_recalled = true; //设置撤回标记。
            //自己撤回时留一份原文，供「重新编辑」；别人撤回时本地本来就没有原文
            if (msg->_from_uid == self_uid) {
                msg->_recalled_text = msg->_msg_content;
                recalled_text = msg->_recalled_text;
            }
            msg->_msg_content.clear();
            msg->_msg_type = ChatMsgType::Text;
            msg->_imageSource.clear();
            msg->_imageWidth = 0; //重置消息标识。
            msg->_imageHeight = 0;
            msg->_file_name.clear();
            msg->_file_size = 0; //设置文件大小。
            msg->_thumb_name.clear();
            msg->_transferProgress = -1;
            msg->_transfer_state = ResourceTransferState::None;
            emit ConversationChanged(thread->_thread_id, peer);
            return true;
        }
        return false;
    };

    bool found = false;
    //遍历 _friend_map 而不是 _friend_list：已删好友但保留历史的会话也在这个索引里
    for (auto it = _friend_map.cbegin(); it != _friend_map.cend() && !found; ++it) {
        if (it.value() && recall(it.value()->_chat_thread, it.key()))
            found = true;
    }
    for (const auto &group : _group_list) {
        if (found)
            break;
        if (group && recall(group->_chat_thread, 0))
            found = true;
    }

    //内存窗口只保留最近一页，更早的消息不在里面，但库里必须一起改：
    //否则切回会话重新读库时，撤回的正文又会出现
    LocalStore::GetInstance()->MarkRecalled(message_id, recalled_text);
    return found;
}

//发送超时或回执报错：只改状态，内容保留，用户可以直接重发
bool UserMgr::MarkMessageFailed(const ConversationRef &conv, const QString &msg_id)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    std::shared_ptr<ChatThreadData> thread;
    ThreadType kind = ThreadType::Private;
    if (!resolveConversation(conv, thread, kind) || !thread)
        return false;

    if (const auto msg = thread->FindByClientId(GetUid(), msg_id);
        msg && msg->_status == ChatMessageStatus::Sending) {
        msg->_status = ChatMessageStatus::Failed;
        emit ConversationChanged(thread->_thread_id, conv._peer_uid);
        return true;
    }
    return false;
}

//重发前先移除旧的失败记录：沿用同一条会让界面出现两条相同内容
bool UserMgr::RemoveChatMessage(const ConversationRef &conv, const QString &msg_id)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    std::shared_ptr<ChatThreadData> thread;
    ThreadType kind = ThreadType::Private;
    if (!resolveConversation(conv, thread, kind) || !thread)
        return false;

    auto &msgs = thread->_chat_msgs;
    //在中查找对应项，查不到时保留末尾位置。
    auto iter = std::find_if(msgs.begin(), msgs.end(),
        [&msg_id](const auto &msg) { return msg && msg->_msg_id == msg_id; });
    if (iter == msgs.end())
        return false;
    msgs.erase(iter); //移除这批消息。
    if (thread->_thread_id > 0)
        LocalStore::GetInstance()->DeleteMessage(thread->_thread_id, msg_id);
    emit ConversationChanged(thread->_thread_id, conv._peer_uid);
    return true;
}

//只为未在阅读的会话累加来自对方的消息。
void UserMgr::IncThreadUnread(qint64 thread_id, qint64 message_id)
{
    if (thread_id <= 0 || thread_id == _active_thread)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (auto data = findThreadData(thread_id)) {
        if (message_id > 0 &&
            (data->_first_unread_id == 0 || message_id < data->_first_unread_id))
            data->_first_unread_id = message_id;
        //收到新的实时消息时，让隐藏或删除过的会话回到列表。
        if (data->_visibility != ThreadVisibility::Visible)
            SetThreadVisibility(thread_id, ThreadVisibility::Visible);
    }
    ++_unread[thread_id];
    LocalStore::GetInstance()->SaveThreadUnread(
        thread_id, _unread.value(thread_id, 0), _at_me_threads.contains(thread_id));
    emit UnreadChanged();
}

void UserMgr::ClearThreadUnread(qint64 thread_id)
{
    if (thread_id <= 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (auto data = findThreadData(thread_id))
        data->_first_unread_id = 0;
    bool changed = _unread.remove(thread_id) > 0;
    //@提醒跟着未读一起清：会话行不该在读完消息后还挂着"[有人@我]"
    changed = _at_me_threads.remove(thread_id) || changed;
    if (changed) {
        LocalStore::GetInstance()->SaveThreadUnread(thread_id, 0, false);
        emit UnreadChanged();
    }
}

int UserMgr::ThreadUnread(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _unread.value(thread_id, 0);
}

bool UserMgr::ThreadAtMe(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _at_me_threads.contains(thread_id);
}

void UserMgr::MarkThreadAtMe(qint64 thread_id)
{
    if (thread_id <= 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (_at_me_threads.contains(thread_id))
        return;
    _at_me_threads.insert(thread_id);
    LocalStore::GetInstance()->SaveThreadUnread(thread_id, _unread.value(thread_id, 0), true);
    emit UnreadChanged();
}

int UserMgr::UnreadTotal() const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    int total = 0;
    for (auto count : _unread)
        total += count;
    return total;
}

//导航角标跳过免打扰和隐藏会话，保留这些会话自己的未读状态。
int UserMgr::UnreadBadgeTotal() const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    int total = 0;
    for (auto it = _unread.cbegin(); it != _unread.cend(); ++it) {
        auto group = _group_map.constFind(it.key());
        if (group != _group_map.constEnd() && *group && (*group)->_muted)
            continue;
        auto data = findThreadData(it.key());
        if (data && (data->_muted || data->_visibility == ThreadVisibility::Hidden))
            continue;
        total += it.value();
    }
    return total;
}

//只记录当前正在阅读的会话，由已读上报处理游标。
void UserMgr::SetActiveThread(qint64 thread_id)
{
    _active_thread = thread_id;
}

//置顶只改本机顺序：会话模型收到 ConversationChanged 后重新排序
void UserMgr::SetThreadPinned(qint64 thread_id, bool pinned)
{
    if (thread_id <= 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto data = findThreadData(thread_id);
    if (!data || data->_pinned == pinned)
        return;
    data->_pinned = pinned;
    LocalStore::GetInstance()->SaveThreadFlags(
        thread_id, pinned, data->_muted, data->_visibility, data->_hidden_after_id);
    emit ConversationChanged(thread_id, FriendIdByThread(thread_id));
}

//单聊免打扰：群聊的免打扰由群资料页写服务端，不走这里
void UserMgr::SetThreadMuted(qint64 thread_id, bool muted)
{
    if (thread_id <= 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto data = findThreadData(thread_id);
    if (!data || data->_muted == muted)
        return;
    data->_muted = muted;
    LocalStore::GetInstance()->SaveThreadFlags(
        thread_id, data->_pinned, muted, data->_visibility, data->_hidden_after_id);
    emit ThreadStateChanged(thread_id);
    emit UnreadChanged(); //导航角标要跳过免打扰的会话
}

//隐藏只改可见性。删除会话时再清理这条会话在列表上的未读和窗口状态。
void UserMgr::SetThreadVisibility(qint64 thread_id, ThreadVisibility visibility)
{
    if (thread_id <= 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto data = findThreadData(thread_id);
    if (!data || data->_visibility == visibility)
        return;
    const auto previous = data->_visibility;
    data->_visibility = visibility;
    auto store = LocalStore::GetInstance();
    data->_hidden_after_id = 0;
    if (visibility == ThreadVisibility::Hidden) {
        //记下本机已知的位置。摘要可能先到，实时消息也可能跑在同步游标前面。
        const auto preview = data->LatestMessage();
        const qint64 preview_id = preview ? preview->_message_id : 0;
        data->_hidden_after_id = std::max({data->_latest_snapshot_id, preview_id,
            LastMessageId(thread_id), store->LastKnownMessageId(thread_id)});
    }
    store->SaveThreadFlags(
        thread_id, data->_pinned, data->_muted, visibility, data->_hidden_after_id);
    if (visibility == ThreadVisibility::Removed) {
        data->_first_unread_id = 0;
        _unread.remove(thread_id);
        _at_me_threads.remove(thread_id);
        store->SaveThreadUnread(thread_id, 0, false);
        if (_active_thread == thread_id)
            _active_thread = 0;
        if (_window_thread == thread_id)
            _window_thread = 0;
    }
    if (visibility != ThreadVisibility::Visible || previous == ThreadVisibility::Hidden)
        emit UnreadChanged();
    emit ConversationChanged(thread_id, FriendIdByThread(thread_id));
}

//手动标为未读时保留隐藏状态，搜索结果仍可展示未读标记。
void UserMgr::MarkThreadUnread(qint64 thread_id, int count)
{
    if (thread_id <= 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    const auto data = findThreadData(thread_id);
    if (data && data->_visibility == ThreadVisibility::Removed)
        SetThreadVisibility(thread_id, ThreadVisibility::Visible);
    _unread[thread_id] = qMax(1, count);
    LocalStore::GetInstance()->SaveThreadUnread(
        thread_id, _unread.value(thread_id, 0), _at_me_threads.contains(thread_id));
    emit UnreadChanged();
}

//按会话追加消息：单聊写好友对象里的容器，群聊写群对象。
//找到容器后统一走 ChatThreadData::AppendMsgs，去重、覆盖回执字段与排序只维护一份
bool UserMgr::AppendChatMsgs(const ConversationRef &conv,
    std::vector<std::shared_ptr<TextChatData>> msgs, qint64 sync_cursor, bool changes)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    std::shared_ptr<ChatThreadData> thread;
    ThreadType kind = ThreadType::Private;
    if (!resolveConversation(conv, thread, kind) || !thread) {
        qCDebug(lcApp) << "append chat msg, thread" << conv._thread_id << "not found";
        return false;
    }
    if (conv._thread_id > 0)
        thread->_thread_id = conv._thread_id;

    const qint64 thread_id = thread->_thread_id;
    auto store = LocalStore::GetInstance();

    //先把整页落库：内存只是当前窗口，库才是这个会话的全量历史。
    //游标与消息同事务提交，崩溃后不会出现"游标前进了、消息缺一页"
    if (thread_id > 0 && store->IsOpen()) {
        //本机删除过的消息仍占服务端游标，但不再进历史和会话预览。
        msgs.erase(std::remove_if(msgs.begin(), msgs.end(),
                       [&](const auto &message) {
                           return message && store->IsMessageHidden(thread_id, message->_msg_id);
                       }),
            msgs.end());
    }

    //历史可能先看到一条尚未上传的附件。保留本机发送对象及其文件路径，
    //只接受服务端的编号、撤回和资源就绪结果。
    for (auto &message : msgs) {
        if (!message)
            continue;
        const auto sending = thread->_sending_media.value(message->_msg_id);
        if (!sending || sending == message || sending->_from_uid != message->_from_uid)
            continue;
        if (message->_recalled) {
            thread->_sending_media.remove(message->_msg_id);
            continue;
        }
        if (message->_message_id <= 0)
            continue;
        sending->_message_id = message->_message_id;
        sending->_thread_id = thread_id;
        if (message->_time > 0)
            sending->_time = message->_time;
        if (message->_resource_ready) {
            sending->_resource_ready = true;
            sending->_transfer_state = ResourceTransferState::Done;
            sending->_transferProgress = 100;
            sending->_status = message->_status;
            thread->_sending_media.remove(message->_msg_id);
        }
        message = sending;
    }

    if (thread_id > 0 && store->IsOpen()) {
        QVector<StoredMessage> stored;
        stored.reserve(static_cast<int>(msgs.size()));
        for (const auto &message : msgs) {
            if (!message)
                continue;
            if (message->_status == ChatMessageStatus::Sent && message->_message_id > 0 &&
                message->_message_id <= thread->_peer_read_id && _user_info &&
                message->_from_uid == _user_info->_uid)
                message->_status = ChatMessageStatus::Read;
            stored.push_back(storedFromMessage(message, thread_id));
        }
        if ((!stored.isEmpty() || sync_cursor > 0) &&
            !store->SaveMessages(
                thread_id, static_cast<int>(kind), conv._peer_uid, stored, sync_cursor, changes))
            return false;
    }
    if (msgs.empty())
        return true;
    for (const auto &message : msgs) {
        if (message && message->IsAttachment() && message->_status == ChatMessageStatus::Sending)
            thread->_sending_media.insert(message->_msg_id, message);
    }

    //只有窗口里正在显示的会话保留整段消息；其余会话只留最新一条做列表预览。
    //这里必须用 _window_thread 而不是 _active_thread：后者在切窗口/上翻时会变成 0，
    //拿它判断会把正在看的历史替换成一条
    const bool keep_window = thread_id > 0 && thread_id == _window_thread;
    if (!store->IsOpen()) {
        //用户关闭持久化或密钥暂不可用时，各会话仍保留一段本次登录的历史。
        constexpr std::size_t max_memory_messages = 120;
        thread->AppendMsgs(msgs);
        auto &rows = thread->_chat_msgs;
        if (rows.size() > max_memory_messages)
            rows.erase(rows.begin(), rows.end() - max_memory_messages);
    } else if (keep_window && _window_has_newer) {
        for (const auto &message : msgs) {
            if (message && (!thread->_later_preview || message->_message_id == 0 ||
                               (thread->_later_preview->_message_id > 0 &&
                                   message->_message_id >= thread->_later_preview->_message_id)))
                thread->_later_preview = message;
        }
        if (changes) {
            for (const auto &message : msgs) {
                if (message && std::any_of(thread->_chat_msgs.begin(), thread->_chat_msgs.end(),
                                   [&message](const auto &row) {
                                       return row && row->_message_id == message->_message_id;
                                   }))
                    thread->AppendMsgs({message});
            }
        }
    } else if (keep_window) {
        //回填的历史页整体比窗口更早，只落库、不进内存：硬插进头部会让正在看的人跳位。
        //窗口为空时（首次打开、库里还没有消息）照常追加，让首屏能显示出来
        const qint64 window_min =
            thread->_chat_msgs.empty() ? 0 : thread->_chat_msgs.front()->_message_id;
        std::vector<std::shared_ptr<TextChatData>> newer;
        newer.reserve(msgs.size());
        for (const auto &message : msgs) {
            if (!message)
                continue;
            if (window_min <= 0 || message->_message_id <= 0 || message->_message_id >= window_min)
                newer.push_back(message);
        }
        if (!newer.empty())
            thread->AppendMsgs(newer);
    } else {
        std::shared_ptr<TextChatData> newest;
        for (const auto &message : msgs) {
            if (!message)
                continue;
            if (!newest || message->_time > newest->_time ||
                (message->_time == newest->_time && message->_message_id > newest->_message_id))
                newest = message;
        }
        if (!newest)
            return true;
        const auto &head = thread->_chat_msgs.empty() ? nullptr : thread->_chat_msgs.back();
        const bool replace =
            !head || newest->_time > head->_time ||
            (newest->_time == head->_time && newest->_message_id >= head->_message_id);
        if (replace) {
            auto &rows = thread->_chat_msgs;
            //替换列表预览时保留正在发送的消息，后续仍需要按客户端标识接回执。
            rows.erase(std::remove_if(rows.begin(), rows.end(),
                           [](const auto &message) {
                               return !message || message->_status != ChatMessageStatus::Sending;
                           }),
                rows.end());
            thread->AppendMsgs({newest});
        }
    }

    //预览字段跟最后一条一起更新：重启后不必为每个会话再查一次消息
    if (thread_id > 0) {
        const auto last = thread->LatestMessage();
        if (last) {
            store->SaveThreadPreview(thread_id, last->_time, last->_msg_content,
                static_cast<int>(last->_msg_type), last->_from_uid, last->_file_name,
                last->_recalled);
        }
    }

    //断线后，新消息可能随历史页回来，延迟上传的附件也可能随变更页变为可用。
    //用消息号判断是否晚于隐藏位置，变更页的游标只负责翻页。
    if (thread->_visibility == ThreadVisibility::Hidden && sync_cursor > 0) {
        const int self = GetUid();
        const bool new_incoming = std::any_of(msgs.cbegin(), msgs.cend(), [&](const auto &message) {
            return message && message->_message_id > thread->_hidden_after_id &&
                   message->_from_uid > 0 && message->_from_uid != self &&
                   message->_msg_type != ChatMsgType::System &&
                   !message->_recalled && message->_resource_ready;
        });
        if (new_incoming) {
            SetThreadVisibility(thread_id, ThreadVisibility::Visible);
            return true;
        }
    }
    emit ConversationChanged(thread_id, conv._peer_uid);
    return true;
}

//本机删除：库已删完后同步内存窗口与列表预览，避免会话行继续显示已删正文
void UserMgr::RemoveChatMsgs(
    qint64 thread_id, const QSet<qint64> &server_ids, const QSet<QString> &client_ids)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto data = findThreadData(thread_id);
    if (!data)
        return;

    auto &msgs = data->_chat_msgs;
    const size_t before = msgs.size();
    //移除这批消息。
    msgs.erase(std::remove_if(msgs.begin(), msgs.end(),
                   [&](const std::shared_ptr<TextChatData> &msg) {
                       if (!msg)
                           return true;
                       return (msg->_message_id > 0 && server_ids.contains(msg->_message_id)) ||
                              (!msg->_msg_id.isEmpty() && client_ids.contains(msg->_msg_id));
                   }),
        msgs.end());
    if (msgs.size() == before)
        return;

    const int peer = FriendIdByThread(thread_id);
    if (msgs.empty()) {
        if (peer > 0) {
            if (auto friend_info = _friend_map.value(peer)) {
                friend_info->_last_msg.clear();
                friend_info->_last_time = 0; //设置最近活动时间。
            }
        }
        if (auto group = _group_map.value(thread_id))
            group->_last_time = 0; //设置最近活动时间。
    }
    emit ConversationChanged(thread_id, peer);
}

//打开会话：用库里最近一页替换内存窗口。库里才是全量，内存只保留看得见的一段，
//会话切走再切回时重新取，长期使用内存不会随历史线性增长
//切换到最近页或搜索锚点时重新装填窗口，只对当前会话保留完整的可见段。
void UserMgr::SetThreadWindow(
    qint64 thread_id, std::vector<std::shared_ptr<TextChatData>> msgs, bool has_newer)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto data = findThreadData(thread_id);
    if (!data)
        return;
    if (thread_id != _window_thread && LocalStore::GetInstance()->IsOpen()) {
        if (auto previous = findThreadData(_window_thread)) {
            auto &rows = previous->_chat_msgs; //等待回执的消息仍需保留，供网络与资源回调更新
            const auto latest = previous->LatestMessage();
            //移除查询结果。
            rows.erase(std::remove_if(rows.begin(), rows.end(),
                           [&](const auto &message) {
                               return message != latest &&
                                      (!message || message->_status != ChatMessageStatus::Sending);
                           }),
                rows.end());
            if (latest && previous->_later_preview)
                previous->AppendMsgs({latest});
            previous->_later_preview.reset();
        }
    }

    _window_has_newer = has_newer;
    if (has_newer)
        data->_later_preview = data->LatestMessage();
    else
        data->_later_preview.reset();
    data->_thread_id = thread_id;
    for (auto &message : msgs) {
        const auto sending = message ? data->_sending_media.value(message->_msg_id) : nullptr;
        if (sending && sending->_from_uid == message->_from_uid && !message->_recalled)
            message = sending;
    }
    data->_chat_msgs = std::move(msgs);
    if (!has_newer)
        data->AppendSendingMedia();
    //从这里开始，这条会话的消息窗口就由内存保留；切走/失焦/上翻都不改变它
    _window_thread = thread_id;
}

//分页已经按消息号排好序，与当前窗口头部的消息不重叠
void UserMgr::PrependChatMsgs(
    qint64 thread_id, const std::vector<std::shared_ptr<TextChatData>> &msgs)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto data = findThreadData(thread_id);
    if (!data || msgs.empty())
        return;

    auto &rows = data->_chat_msgs;
    rows.insert(rows.begin(), msgs.begin(), msgs.end()); //登记到查询结果。
    emit MessagesPrepended(thread_id, static_cast<int>(msgs.size()));
}

void UserMgr::AppendWindowPage(
    qint64 thread_id, const std::vector<std::shared_ptr<TextChatData>> &msgs, bool has_newer)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto data = findThreadData(thread_id);
    if (!data)
        return;

    auto &rows = data->_chat_msgs;
    for (const auto &message : msgs) {
        const auto sending = message ? data->_sending_media.value(message->_msg_id) : nullptr;
        const bool matches = sending && sending->_from_uid == message->_from_uid && !message->_recalled;
        rows.push_back(matches ? sending : message);
    }
    _window_has_newer = has_newer;
    if (!has_newer) {
        if (data->_later_preview && data->_later_preview->_message_id == 0)
            data->AppendMsgs({data->_later_preview});
        data->_later_preview.reset();
        data->AppendSendingMedia();
    }
    emit ConversationChanged(thread_id, FriendIdByThread(thread_id));
}

//清除单个会话的历史：会话、游标与最后活动时间都保留，列表顺序不会突然变化
void UserMgr::ClearThreadHistory(qint64 thread_id)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto data = findThreadData(thread_id);
    if (!data)
        return;
    data->_chat_msgs.clear();
    data->_later_preview.reset();
    if (_window_thread == thread_id)
        _window_has_newer = false; //重置窗口后面是否还有消息。
    LocalStore::GetInstance()->ClearThreadMessages(thread_id);
    const int peer = FriendIdByThread(thread_id);
    if (auto info = _friend_map.value(peer))
        info->_last_msg.clear();
    emit ConversationChanged(thread_id, peer);
    emit DraftsCleared(thread_id);
}

//清除全部聊天记录：好友、群、会话都在，只是打开后是空的
void UserMgr::ClearAllHistory()
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    for (auto it = _friend_map.begin(); it != _friend_map.end(); ++it) {
        if (!it.value())
            continue;
        it.value()->_chat_thread->_chat_msgs.clear();
        it.value()->_chat_thread->_later_preview.reset();
        it.value()->_last_msg.clear();
    }
    for (const auto &group : _group_list) {
        if (group) {
            group->_chat_thread->_chat_msgs.clear();
            group->_chat_thread->_later_preview.reset();
        }
    }
    _window_has_newer = false; //重置窗口后面是否还有消息。
    LocalStore::GetInstance()->ClearAllMessages();
    emit FriendListChanged(); //通知联系人列表刷新索引。
    emit GroupListChanged();
    emit DraftsCleared(0);
    //清空全部历史时，窗口里正在显示的那条会话也要刷新；它可能不在前台
    const qint64 open_thread = _window_thread > 0 ? _window_thread : _active_thread;
    if (open_thread > 0)
        emit ConversationChanged(open_thread, FriendIdByThread(open_thread));
}

//无论创建成功还是失败都要清掉 pending，否则该好友之后不会再重试建会话
void UserMgr::SetThreadId(int friend_id, qint64 thread_id)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto info = GetFriendById(friend_id);
    _pending_private_chats.remove(friend_id);
    if (thread_id <= 0 || !info || info->_chat_thread->_thread_id == thread_id)
        return;
    emit FriendListAboutToChange();
    info->_chat_thread->_thread_id = thread_id;
    LocalStore::GetInstance()->EnsureThread(
        thread_id, static_cast<int>(ThreadType::Private), friend_id);
    emit FriendListChanged(); //通知联系人列表刷新索引。
}

bool UserMgr::HasPendingPrivateChat(int friend_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _pending_private_chats.value(friend_id, false);
}

void UserMgr::MarkPrivateChatPending(int friend_id, bool pending)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (pending)
        _pending_private_chats[friend_id] = true;
    else
        _pending_private_chats.remove(friend_id);
}

//按会话找消息容器：群聊查群索引，单聊先按 thread 再按对方 uid 回落
std::shared_ptr<ChatThreadData> UserMgr::findThreadData(qint64 thread_id) const
{
    if (thread_id <= 0)
        return {};
    auto group = _group_map.constFind(thread_id);
    if (group != _group_map.constEnd())
        return (*group)->_chat_thread;
    for (const auto &info : _friend_list) {
        if (info && info->_chat_thread->_thread_id == thread_id)
            return info->_chat_thread;
    }
    for (auto it = _friend_map.cbegin(); it != _friend_map.cend(); ++it) {
        if (it.value() && it.value()->_chat_thread->_thread_id == thread_id)
            return it.value()->_chat_thread;
    }
    return {};
}

bool UserMgr::resolveConversation(
    const ConversationRef &conv, std::shared_ptr<ChatThreadData> &data, ThreadType &kind) const
{
    kind = conv._kind;
    if (conv._kind == ThreadType::Group) {
        auto it = _group_map.constFind(conv._thread_id);
        if (it == _group_map.constEnd() || !(*it))
            return false;
        data = (*it)->_chat_thread;
        return true;
    }

    //单聊优先按 thread_id 找；刚加好友还没建会话时用对方 uid 回落到好友对象
    if (conv._thread_id > 0) {
        auto thread = findThreadData(conv._thread_id);
        if (thread) {
            data = thread;
            return true;
        }
    }
    auto it = _friend_map.constFind(conv._peer_uid);
    if (it == _friend_map.constEnd() || !(*it))
        return false;
    data = (*it)->_chat_thread;
    return true;
}

//发送回执按 msgid 找到原消息，补上服务端 ID 和状态；
//待确认消息原本排在末尾，拿到 ID 后要重新排序才能落到正确位置
void UserMgr::UpdateChatMessage(
    const ConversationRef &conv, const QString &msg_id, qint64 message_id, ChatMessageStatus status)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    std::shared_ptr<ChatThreadData> thread;
    ThreadType kind = ThreadType::Private;
    if (!resolveConversation(conv, thread, kind) || !thread)
        return;
    if (const auto message = thread->FindByClientId(GetUid(), msg_id)) {
        const bool was_in_window = std::find(thread->_chat_msgs.cbegin(),
            thread->_chat_msgs.cend(), message) != thread->_chat_msgs.cend();
        if (message_id > 0)
            message->_message_id = message_id;
        if (conv._thread_id > 0)
            message->_thread_id = conv._thread_id;
        message->_status = status == ChatMessageStatus::Sent && message->_message_id > 0 &&
                                   message->_message_id <= thread->_peer_read_id
                               ? ChatMessageStatus::Read
                               : status;
        if (status == ChatMessageStatus::Failed && message->IsAttachment()) {
            message->_transfer_state = ResourceTransferState::Failed;
            message->_transferProgress = -1;
        }
        if (message->_status == ChatMessageStatus::Sending && message->IsAttachment())
            thread->_sending_media.insert(msg_id, message);
        else
            thread->_sending_media.remove(msg_id);
        if (was_in_window)
            thread->AppendMsgs({message});
        //整条重新落库：发消息时会话可能还没有 thread_id，那时库里并没有这一行，
        //只做 UPDATE 会永远补不上；这里按主键合并，存在就改、不存在就插
        const qint64 tid = conv._thread_id > 0 ? conv._thread_id : thread->_thread_id;
        if (tid > 0)
            LocalStore::GetInstance()->SaveMessage(
                tid, static_cast<int>(kind), conv._peer_uid, storedFromMessage(message, tid));
        emit ConversationChanged(thread->_thread_id, conv._peer_uid);
        return;
    }
    if (conv._thread_id > 0 && message_id > 0) {
        const auto result = status == ChatMessageStatus::Sent && message_id <= thread->_peer_read_id
                                ? ChatMessageStatus::Read
                                : status;
        LocalStore::GetInstance()->UpdateMessageAck(conv._thread_id, msg_id, message_id,
            QDateTime::currentSecsSinceEpoch(), static_cast<int>(result));
    }
}

std::shared_ptr<TextChatData> UserMgr::FindMessage(qint64 message_id, qint64 *thread_id) const
{
    if (message_id <= 0)
        return {};
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    for (const auto &info : _friend_list) {
        if (!info)
            continue;
        for (const auto &message : info->_chat_thread->_chat_msgs) {
            if (message && message->_message_id == message_id) {
                if (thread_id)
                    *thread_id = info->_chat_thread->_thread_id;
                return message;
            }
        }
    }
    for (const auto &group : _group_list) {
        if (!group)
            continue;
        for (const auto &message : group->_chat_thread->_chat_msgs) {
            if (message && message->_message_id == message_id) {
                if (thread_id)
                    *thread_id = group->_thread_id;
                return message;
            }
        }
    }
    return {};
}

std::shared_ptr<TextChatData> UserMgr::FindOwnMessage(
    const QString &msg_id, qint64 *thread_id) const
{
    if (msg_id.isEmpty())
        return {};
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    const int sender = _user_info ? _user_info->_uid : 0; //发送回调只按本人的客户端消息号查找。
    for (const auto &info : std::as_const(_friend_map)) {
        if (!info)
            continue;
        if (auto message = info->_chat_thread->FindByClientId(sender, msg_id)) {
            if (thread_id)
                *thread_id = info->_chat_thread->_thread_id;
            return message;
        }
    }
    for (const auto &group : _group_list) {
        if (!group)
            continue;
        if (auto message = group->_chat_thread->FindByClientId(sender, msg_id)) {
            if (thread_id)
                *thread_id = group->_thread_id;
            return message;
        }
    }
    return {};
}

//断线时把所有还在「发送中」的消息标失败，避免界面一直转圈
void UserMgr::FailPendingMessages()
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto fail = [](const std::shared_ptr<ChatThreadData> &thread, int peer,
                    std::function<void(qint64, int)> notify) {
        if (!thread)
            return;
        bool changed = false;
        for (const auto &message : thread->_chat_msgs) {
            if (!message || message->_status != ChatMessageStatus::Sending ||
                message->IsAttachment())
                continue;
            message->_status = ChatMessageStatus::Failed;
            changed = true;
        }
        if (changed)
            notify(thread->_thread_id, peer);
    };
    //附件可能在当前窗口之外。先收集编号，再用统一的失败入口逐条落库。
    QStringList uploads;
    for (const auto &info : std::as_const(_friend_map)) {
        if (!info)
            continue;
        fail(info->_chat_thread, info->_uid,
            [this](qint64 thread, int peer) { emit ConversationChanged(thread, peer); });
        uploads.append(info->_chat_thread->_sending_media.keys());
    }
    for (const auto &group : _group_list) {
        if (!group)
            continue;
        fail(group->_chat_thread, 0,
            [this](qint64 thread, int peer) { emit ConversationChanged(thread, peer); });
        uploads.append(group->_chat_thread->_sending_media.keys());
    }
    for (const auto &id : uploads)
        FailResourceUpload(id);
}

//会话与好友是 1:1 映射，两个方向互相查找；都只在已加好友范围内有效
qint64 UserMgr::ThreadId(int friend_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto it = _friend_map.constFind(friend_id);
    return it == _friend_map.cend() ? 0 : it.value()->_chat_thread->_thread_id;
}

int UserMgr::FriendIdByThread(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    for (const auto &info : _friend_list)
        if (info && info->_chat_thread->_thread_id == thread_id)
            return info->_uid;
    for (auto it = _friend_map.cbegin(); it != _friend_map.cend(); ++it) {
        if (it.value() && it.value()->_chat_thread->_thread_id == thread_id)
            return it.key();
    }
    return 0;
}

std::shared_ptr<ChatThreadData> UserMgr::ThreadData(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return findThreadData(thread_id);
}

ThreadType UserMgr::ThreadKind(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _group_map.contains(thread_id) ? ThreadType::Group : ThreadType::Private;
}

int UserMgr::ThreadPeer(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return FriendIdByThread(thread_id);
}

QString UserMgr::ThreadTitle(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto group = _group_map.constFind(thread_id);
    if (group != _group_map.constEnd() && (*group))
        return (*group)->_name;
    const int peer = FriendIdByThread(thread_id);
    auto info = peer > 0 ? _friend_map.value(peer) : nullptr;
    if (!info)
        return {};
    return DisplayName(info->_back, info->_nick, info->_name);
}

bool UserMgr::ThreadMuted(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    //群免打扰以服务端 grp.muted 为准；单聊用 thread 上的本地标记
    auto group = _group_map.constFind(thread_id);
    if (group != _group_map.constEnd() && (*group))
        return (*group)->_muted;
    auto data = findThreadData(thread_id);
    return data && data->_muted;
}

int UserMgr::ThreadMemberCount(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto group = _group_map.constFind(thread_id);
    return group == _group_map.constEnd() || !(*group) ? 0 : (*group)->_member_count;
}

//历史消息按最大 message_id 继续翻页；待确认消息 ID 为 0，不参与游标
qint64 UserMgr::LastMessageId(qint64 thread_id) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto thread = findThreadData(thread_id);
    if (thread) {
        for (auto it = thread->_chat_msgs.rbegin(); it != thread->_chat_msgs.rend(); ++it) {
            if (*it && (*it)->_message_id > 0)
                return (*it)->_message_id;
        }
    }
    return 0;
}
