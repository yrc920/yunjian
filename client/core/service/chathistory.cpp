#include "chatservice.h"

#include "core/state/chatdata.h"
#include "core/state/usermgr.h"
#include "core/store/localstore.h"
#include "protocol/Protocol.h"

#include <memory>
#include <QFileInfo>
#include <QString>
#include <utility>
#include <vector>

//消息窗从本地库取一段。记录的事实字段从库还原，资源是否可打开再按本机文件判断。

namespace {
//打开会话先取一页：够铺满一屏，又不会在切换会话时一次读太多
constexpr int kWindowPageSize = 40;
}

//把库里的一行还原成内存消息。历史同步与本地翻页共用这里，
//两边的字段解释只有一份，不会出现"从服务器拉回来能显示、从库里读回来不能"的分叉
std::shared_ptr<TextChatData> ChatService::MessageFromStored(const StoredMessage &row, int selfUid)
{
    auto message = std::make_shared<TextChatData>(row.client_msg_id, row.content, row.sender_id,
        row.recv_id, row.server_id, row.thread_id, static_cast<ChatMessageStatus>(row.status));
    //"发送中"不能跨进程存在：崩溃或强退后统一显示为失败，等下一次同步把真实状态带回来
    if (message->_status == ChatMessageStatus::Sending)
        message->_status = ChatMessageStatus::Failed;
    message->_msg_type = static_cast<ChatMsgType>(row.msg_type);
    message->_time = row.created_at;
    message->_recalled = row.recalled;
    message->_recalled_text = row.recalled_text;
    message->_resource_name = row.resource_name;
    message->_resource_md5 = row.resource_md5;
    message->_resource_ready = row.resource_ready;
    message->_file_name = row.file_name;
    message->_file_size = row.file_size;
    message->_thumb_name = row.thumb_name;
    message->_mentions = row.mentions.split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (message->_status == ChatMessageStatus::Sent && row.is_read)
        message->_status = ChatMessageStatus::Read;
    //服务端的群系统消息没有客户端消息号，补一个稳定键，参与去重与模型缓存
    if (message->_msg_id.isEmpty() && row.server_id > 0)
        message->_msg_id = QStringLiteral("srv:%1").arg(row.server_id);

    if (message->_msg_type == ChatMsgType::Image) {
        //服务端历史的 content 存图片资源名，本机缓存则把它单独存一列。
        if (message->_resource_name.isEmpty())
            message->_resource_name = row.content;
        message->_msg_content.clear();
    } else if (message->_msg_type == ChatMsgType::Video || message->_msg_type == ChatMsgType::File) {
        //视频/文件的历史 content 是元数据 JSON；本地库把这些字段拆成了列，
        //两条来源都在这里合并，缺哪边就用另一边的值
        QString fileName = row.file_name;
        QString thumb = row.thumb_name;
        QString resource = row.resource_name;
        qint64 size = row.file_size;
        QString parsed_name, parsed_thumb, parsed_resource;
        qint64 parsed_size = 0;
        if (ParseResourceMeta(
                row.content, &parsed_name, &parsed_size, &parsed_thumb, &parsed_resource)) {
            if (!parsed_resource.isEmpty())
                resource = parsed_resource;
            if (!parsed_name.isEmpty())
                fileName = parsed_name;
            if (parsed_size > 0)
                size = parsed_size;
            if (!parsed_thumb.isEmpty())
                thumb = parsed_thumb;
        }
        message->_resource_name = resource;
        message->_file_name = fileName.isEmpty() ? resource : fileName;
        message->_file_size = size;
        message->_thumb_name = thumb;
        message->_msg_content.clear(); //元数据不是正文，不能画进气泡
    }

    if (row.recalled)
        return message;
    if (!row.resource_ready && row.sender_id != selfUid) {
        message->_transfer_state = ResourceTransferState::WaitingUpload;
    } else {
        hydrateLocal(message);
        if (!row.resource_ready) {
            message->_status = ChatMessageStatus::Failed;
            message->_transfer_state = ResourceTransferState::Failed;
        }
    }
    return message;
}

//打开会话：用库里最近一页替换内存窗口
bool ChatService::OpenWindow(qint64 threadId)
{
    auto *mgr = UserMgr::GetInstance().get();
    auto thread = mgr->ThreadData(threadId);
    if (!thread)
        return false;

    bool hasOlder = false;
    auto *store = LocalStore::GetInstance().get();
    if (!store->IsOpen()) {
        mgr->SetThreadWindow(threadId, thread->_chat_msgs);
        return false;
    }

    const auto rows = store->LoadNewest(threadId, kWindowPageSize, &hasOlder);
    std::vector<std::shared_ptr<TextChatData>> messages;
    messages.reserve(static_cast<size_t>(rows.size()));
    for (const auto &row : rows)
        messages.push_back(MessageFromStored(row, mgr->GetUid())); //追加到这批消息。
    mgr->SetThreadWindow(threadId, std::move(messages));
    return hasOlder;
}

//搜索定位与手动翻页读取同一段按消息号排序的本地历史
//定位搜索结果时同时取锚点前后的消息，继续滚动仍然走原时间线。
bool ChatService::OpenWindowAt(qint64 threadId, qint64 messageId, bool &hasOlder, bool &hasNewer)
{
    auto *mgr = UserMgr::GetInstance().get();
    if (messageId <= 0 || !mgr->ThreadData(threadId))
        return false;

    auto *store = LocalStore::GetInstance().get();
    //按锚点从本机取一页历史。
    const auto before = store->LoadPage(threadId, messageId + 1, kWindowPageSize, true, &hasOlder);
    if (before.isEmpty() || before.constLast().server_id != messageId)
        return false;
    const auto after = store->LoadPage(threadId, messageId, kWindowPageSize, false, &hasNewer);

    std::vector<std::shared_ptr<TextChatData>> messages;
    messages.reserve(static_cast<size_t>(before.size() + after.size()));
    for (const auto &row : before)
        messages.push_back(MessageFromStored(row, mgr->GetUid())); //追加到这批消息。
    for (const auto &row : after)
        messages.push_back(MessageFromStored(row, mgr->GetUid())); //追加到这批消息。
    mgr->SetThreadWindow(threadId, std::move(messages), hasNewer);
    return true;
}

bool ChatService::LoadWindowPage(qint64 threadId, bool older)
{
    auto *mgr = UserMgr::GetInstance().get();
    auto thread = mgr->ThreadData(threadId);
    if (!thread || thread->_chat_msgs.empty())
        return false;

    const qint64 anchor =
        older ? thread->_chat_msgs.front()->_message_id : mgr->LastMessageId(threadId);
    if (anchor <= 0)
        return false;

    bool hasMore = false;
    const auto rows =
        //按锚点从本机取一页历史。
        LocalStore::GetInstance()->LoadPage(threadId, anchor, kWindowPageSize, older, &hasMore);
    std::vector<std::shared_ptr<TextChatData>> messages;
    messages.reserve(static_cast<size_t>(rows.size()));
    for (const auto &row : rows)
        messages.push_back(MessageFromStored(row, mgr->GetUid())); //追加到这批消息。
    if (older)
        mgr->PrependChatMsgs(threadId, messages);
    else
        mgr->AppendWindowPage(threadId, messages, hasMore);
    return hasMore;
}
