#include "chatbridge.h"

#include "core/service/chatservice.h"
#include "core/service/sessionservice.h"
#include "core/state/chatdata.h"
#include "core/state/userdata.h"
#include "core/state/usermgr.h"
#include "core/store/localstore.h"
#include "protocol/Protocol.h"

#include <memory>
#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUuid>
#include <QVariant>
#include <QVector>
#include <vector>

//消息操作以服务端消息号或本地消息号定位。历史查询在后台读 SQLite，结果回来后再切换会话。

namespace {
struct SelectedMessage {
    QString client_id;
    qint64 server_id = 0;
};

QVector<SelectedMessage> parseSelectedMessages(const QVariantList &keys)
{
    QVector<SelectedMessage> selected;
    selected.reserve(keys.size());
    for (const QVariant &key : keys) {
        const QVariantMap item = key.toMap();
        SelectedMessage message;
        message.client_id = item.value(QStringLiteral("msgId")).toString();
        message.server_id = item.value(QStringLiteral("messageId")).toLongLong();
        if (!message.client_id.isEmpty() || message.server_id > 0)
            selected.push_back(message); //追加到当前选中项。
    }
    return selected;
}

bool isSelectedMessage(
    const std::shared_ptr<TextChatData> &message, const QVector<SelectedMessage> &selected)
{
    if (!message)
        return false;
    for (const auto &item : selected) {
        if (item.server_id > 0 && message->_message_id == item.server_id)
            return true;
        if (!item.client_id.isEmpty() && message->_msg_id == item.client_id)
            return true;
    }
    return false;
}
} // namespace

//撤回：只发消息号，服务端按库里的记录判断归属与时间窗
void ChatBridge::recallMessage(qint64 messageId)
{
    //按服务端消息号提交撤回请求，是否成功由回包决定。
    ChatService::GetInstance()->RecallMessage(messageId);
}

int ChatBridge::retryMessage(const QString &msgId)
{
    const ConversationRef conv = currentConversation();
    //关系已经断开时不再把消息重新塞进队列：服务端只会再拒一次，界面却像没反应
    if (conv._kind == ThreadType::Private && conv._peer_uid > 0) {
        auto info = UserMgr::GetInstance()->GetFriendById(conv._peer_uid);
        if ((info && !info->_is_friend) || _notFriendUid == conv._peer_uid)
            return 1;
    }
    return ChatService::GetInstance()->RetryMessage(conv, msgId) ? 0 : 2;
}

//多选转发：按当前消息顺序逐条重发，文本用原文，媒体复用本机文件重新上传
//合并转发：选中消息打成快照，最多 20 条、整包 6KB，作为一条 type=7 的消息发出。
//快照只存展示需要的字段，不引用原消息 id——换会话之后原消息的可见性不成立
//合并转发携带消息快照，不依赖目标会话能读取原聊天记录。
int ChatBridge::mergeForwardMessages(
    const QVariantList &keys, qint64 targetThreadId, int targetKind, int targetPeerUid)
{
    auto *mgr = UserMgr::GetInstance().get();
    auto data = mgr->ThreadData(_currentThreadId);
    if (!data || targetThreadId <= 0)
        return 0;
    const auto selected = parseSelectedMessages(keys);
    if (selected.isEmpty())
        return 0;

    std::vector<std::shared_ptr<TextChatData>> chosen; //先快照：发送过程中模型会继续追加消息
    for (const auto &message : data->_chat_msgs) {
        if (message && isSelectedMessage(message, selected) && !message->_recalled)
            chosen.push_back(message);
    }
    if (chosen.empty())
        return 0;
    if (chosen.size() > 20)
        chosen.erase(chosen.begin(), chosen.begin() + (chosen.size() - 20));

    const auto sender_name = [this, mgr](int uid) -> QString {
        if (uid == mgr->GetUid()) {
            const QString name = myName();
            return name.isEmpty() ? tr("我") : name;
        }
        if (auto friend_info = mgr->GetFriendById(uid))
            return DisplayName(friend_info->_back, friend_info->_nick, friend_info->_name);
        return tr("群成员");
    };

    QJsonArray items;
    for (const auto &message : chosen) {
        QJsonObject item;
        item.insert("n", sender_name(message->_from_uid));
        item.insert("t", static_cast<double>(message->_time));
        switch (message->_msg_type) {
        case ChatMsgType::Image:
            item.insert("k", "image");
            item.insert("c", tr("[图片]"));
            break;
        case ChatMsgType::Video:
            item.insert("k", "video");
            item.insert("c", tr("[视频]"));
            break;
        case ChatMsgType::File:
            item.insert("k", "file");
            item.insert("c", tr("[文件]"));
            break;
        case ChatMsgType::MergeRecord:
            item.insert("k", "text");
            item.insert("c", tr("[聊天记录]"));
            break;
        default: {
            QString text = message->_msg_content;
            if (text.size() > 200)
                text = text.left(200) + QStringLiteral("…");
            item.insert("k", "text");
            item.insert("c", text);
            break;
        }
        }
        items.append(item); //追加到当前批次的条目。
    }

    QString title;
    if (_currentKind == static_cast<int>(ThreadType::Group)) {
        auto group = mgr->GetGroup(_currentThreadId);
        title = group && !group->_name.isEmpty() ? group->_name : tr("群聊");
    } else {
        //单聊标题写对方的名字：myName() 是自己的显示名，写成"与我的聊天记录"会指错人
        const auto peer = mgr->GetFriendById(_currentUid);
        const QString name = peer ? DisplayName(peer->_back, peer->_nick, peer->_name) : QString();
        title = tr("与%1的聊天记录").arg(name.isEmpty() ? tr("对方") : name);
    }

    QJsonObject root;
    root.insert("title", title);
    root.insert("items", items);
    //超出 6KB 从末尾往前删，保证能通过服务端校验
    QByteArray encoded = QJsonDocument(root).toJson(QJsonDocument::Compact);
    while (encoded.size() > 5800 && items.size() > 1) {
        items.removeLast();
        root.insert("items", items);
        encoded = QJsonDocument(root).toJson(QJsonDocument::Compact);
    }
    if (items.isEmpty())
        return 0;
    root.insert("count", items.size());
    encoded = QJsonDocument(root).toJson(QJsonDocument::Compact);

    ConversationRef target;
    target._thread_id = targetThreadId;
    target._kind =
        targetKind == static_cast<int>(ThreadType::Group) ? ThreadType::Group : ThreadType::Private;
    target._peer_uid = target._kind == ThreadType::Private ? targetPeerUid : 0;
    if (target._kind == ThreadType::Private && target._peer_uid <= 0)
        return 0;

    const int sent = items.size();
    return ChatService::GetInstance()->sendText(
               target, QString::fromUtf8(encoded), {}, static_cast<int>(ChatMsgType::MergeRecord))
               ? sent
               : 0;
}

int ChatBridge::forwardMessages(
    const QVariantList &keys, qint64 targetThreadId, int targetKind, int targetPeerUid)
{
    auto *mgr = UserMgr::GetInstance().get();
    auto data = mgr->ThreadData(_currentThreadId);
    if (!data || targetThreadId <= 0)
        return 0;
    const auto selected = parseSelectedMessages(keys);
    if (selected.isEmpty())
        return 0;

    ConversationRef target;
    target._thread_id = targetThreadId;
    target._kind =
        targetKind == static_cast<int>(ThreadType::Group) ? ThreadType::Group : ThreadType::Private;
    target._peer_uid = target._kind == ThreadType::Private ? targetPeerUid : 0;
    if (target._kind == ThreadType::Private && target._peer_uid <= 0)
        return 0;

    auto chat = ChatService::GetInstance();
    //先快照选中的消息：sendText/sendImage 会往同一个 _chat_msgs 里追加，
    //直接遍历原容器会在扩容时失效，表现为只转发了第一条
    std::vector<std::shared_ptr<TextChatData>> chosen;
    for (const auto &message : data->_chat_msgs) {
        if (isSelectedMessage(message, selected))
            chosen.push_back(message);
    }

    int sent = 0;
    for (const auto &message : chosen) {
        if (!message || message->_recalled)
            continue;
        if (message->_msg_type == ChatMsgType::System)
            continue;

        QString localPath = message->_local_path;
        if (localPath.isEmpty() && message->_imageSource.startsWith(QStringLiteral("file:")))
            localPath = QUrl(message->_imageSource).toLocalFile();

        bool ok = false;
        switch (message->_msg_type) {
        case ChatMsgType::Text:
            ok = !message->_msg_content.isEmpty() && chat->sendText(target, message->_msg_content);
            break;
        case ChatMsgType::Image:
            if (QFileInfo::exists(localPath)) {
                const QString thumb =
                    message->_imageSource.isEmpty() ? localPath : message->_imageSource;
                ok = chat->sendImage(
                    target, thumb, localPath, message->_imageWidth, message->_imageHeight);
            }
            break;
        case ChatMsgType::Video:
            if (QFileInfo::exists(localPath))
                ok = chat->sendVideo(target, localPath, message->_file_name, message->_file_size);
            break;
        case ChatMsgType::File:
            if (QFileInfo::exists(localPath))
                ok = chat->sendFile(target, localPath, message->_file_name, message->_file_size);
            break;
        case ChatMsgType::MergeRecord:
            //合并记录本身就是文本帧，原样再发一次，不做二次截断
            ok = !message->_msg_content.isEmpty() &&
                 chat->sendText(
                     target, message->_msg_content, {}, static_cast<int>(ChatMsgType::MergeRecord));
            break;
        default:
            break;
        }
        if (ok)
            ++sent;
    }
    return sent;
}

//本机删除：库与内存一起移除；服务端记录保持不动，重新安装/清库后仍可能同步回来
//把已入库和仍在发送的消息分别按各自编号归类，之后一次更新本机缓存。
int ChatBridge::deleteMessages(const QVariantList &keys)
{
    if (_currentThreadId <= 0)
        return 0;
    auto *mgr = UserMgr::GetInstance().get();
    auto data = mgr->ThreadData(_currentThreadId);
    if (!data)
        return 0;
    const auto selected = parseSelectedMessages(keys);
    if (selected.isEmpty())
        return 0;

    QVector<qint64> serverIds;
    QStringList clientIds;
    QSet<qint64> serverSet;
    QSet<QString> clientSet;
    int removed = 0;
    for (const auto &message : data->_chat_msgs) {
        if (!isSelectedMessage(message, selected))
            continue;
        ++removed;
        if (message->_message_id > 0) {
            serverIds.push_back(message->_message_id);
            serverSet.insert(message->_message_id);
        }
        if (!message->_msg_id.isEmpty()) {
            clientIds.push_back(message->_msg_id);
            clientSet.insert(message->_msg_id);
        }
    }
    if (removed == 0)
        return 0;

    LocalStore::GetInstance()->DeleteMessages(_currentThreadId, serverIds, clientIds);
    mgr->RemoveChatMsgs(_currentThreadId, serverSet, clientSet);
    if (_messages)
        _messages->reload();
    return removed;
}

//把编辑器片段送出去：图片先挂本地消息再落库上传，文字直接进协议。
//任意一段失败就返回 false，QML 因此保留输入内容
int ChatBridge::sendParts(const QVariantList &parts)
{
    const ConversationRef conv = currentConversation();
    const bool ready = conv._kind == ThreadType::Group
                           ? UserMgr::GetInstance()->GetGroup(conv._thread_id) != nullptr
                           : UserMgr::GetInstance()->GetFriendById(conv._peer_uid) != nullptr;
    if (!SessionService::GetInstance()->isReady() || !ready) {
        _chatNotice = tr("连接恢复后再试，草稿已保留");
        emit chatNoticeChanged();
        return 0;
    }

    //单聊关系已断：不再把消息塞进队列。顶部横条说明原因，这里补一条即时提示，
    //让"点发送没反应"变成"明确告诉我发不出去"
    if (conv._kind == ThreadType::Private) {
        auto info = UserMgr::GetInstance()->GetFriendById(conv._peer_uid);
        if (info && (!info->_is_friend || info->isAccountClosed())) {
            _chatNotice = info->isAccountClosed() ? tr("对方账号已注销，只能查看历史消息")
                                                  : tr("你已删除对方，发送朋友验证后才能继续聊天");
            emit chatNoticeChanged();
            return 0;
        }
    } else {
        auto group = UserMgr::GetInstance()->GetGroup(conv._thread_id);
        if (group && group->_left_state != 0) {
            _chatNotice = tr("你已经不在这个群里，只能查看历史消息");
            emit chatNoticeChanged();
            return 0;
        }
    }

    bool hasContent = false;
    for (const QVariant &part : parts) {
        const QVariantMap item = part.toMap();
        const QString kind = item.value("kind").toString();
        hasContent |= kind == "image" || kind == "video" || kind == "file" ||
                      !item.value("text").toString().trimmed().isEmpty();
    }
    if (!hasContent)
        return 0;

    //先检查整批附件都在本机，避免发到一半才失败、留下半批消息
    for (const QVariant &part : parts) {
        const QVariantMap item = part.toMap();
        const QString kind = item.value("kind").toString();
        const QString path =
            kind == "image" ? item.value("upload").toString() : item.value("path").toString();
        if ((kind == "image" && path.isEmpty()) || kind == "text")
            continue;
        //先核实这个路径仍在本机文件系统中。
        if (!QFileInfo(path).isFile()) {
            _chatNotice = tr("找不到附件，请移除后重新添加");
            emit chatNoticeChanged();
            return 0;
        }
    }
    //按编辑器顺序发送：文本分帧，图片先发 4010，视频/文件先发 4013；
    //回执到达后再把资源交给资源服务器。@ 名单只挂在文本段上
    loadLatestMessages();
    int sent = 0;
    QStringList sent_uploads;
    for (const QVariant &part : parts) {
        const QVariantMap item = part.toMap();
        const QString kind = item.value("kind").toString();
        if (kind == "image") {
            const QString upload = item.value("upload").toString();
            //source 是气泡缩略图，upload 是输入区预先压缩好的上传文件
            if (!ChatService::GetInstance()->sendImage(conv, item.value("source").toString(),
                    upload, item.value("width").toInt(), item.value("height").toInt()))
                break;
            if (!upload.isEmpty())
                sent_uploads.append(upload);
        } else if (kind == "video") {
            if (!ChatService::GetInstance()->sendVideo(conv, item.value("path").toString(),
                    item.value("name").toString(), item.value("size").toLongLong()))
                break;
        } else if (kind == "file") {
            if (!ChatService::GetInstance()->sendFile(conv, item.value("path").toString(),
                    item.value("name").toString(), item.value("size").toLongLong()))
                break;
        } else if (!item.value("text").toString().trimmed().isEmpty() &&
                   !ChatService::GetInstance()->sendText(conv, item.value("text").toString(),
                       item.value("mentions").toStringList())) {
            break;
        }
        ++sent;
    }
    //整批成功后删除输入区临时压缩图；但 source 与 upload 指向同一文件时不能删，
    //否则气泡缩略图会立刻变成空白（调用方也可能把永久路径当 source 传入）
    QSet<QString> keep_paths;
    for (int i = 0; i < parts.size(); ++i) {
        const QVariantMap item = parts.at(i).toMap();
        if (item.value("kind").toString() != "image")
            continue;
        const QString source = item.value("source").toString();
        if (i >= sent)
            keep_paths.insert(item.value("upload").toString());
        if (source.startsWith(QStringLiteral("file:")))
            keep_paths.insert(QUrl(source).toLocalFile());
        else if (!source.isEmpty() && QFileInfo(source).isFile())
            keep_paths.insert(source);
    }
    for (const QString &path : sent_uploads) {
        if (!keep_paths.contains(path))
            QFile::remove(path);
    }
    if (sent < parts.size()) {
        _chatNotice = sent > 0 ? tr("部分内容未发出，已留在输入框") : tr("发送失败，内容已保留");
        emit chatNoticeChanged();
    }
    return sent;
}
