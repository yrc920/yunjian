#include "chatservice.h"

#include "core/service/fileservice.h"
#include "core/service/groupservice.h"
#include "core/state/chatdata.h"
#include "core/state/usermgr.h"
#include "network/filetcpmgr.h"
#include "network/transferdata.h"
#include "protocol/Protocol.h"

#include <memory>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QUrl>

//接收通知和历史同步都可能引用同一个文件，下载按资源归属合并，视频本体和首帧各走各的进度。

QString ChatService::ResourcePath(ChatMsgType type, const QString &name)
{
    return UserMgr::ResourcePath(type, name); //附件本体的位置按当前账号和资源类型计算。
}

QString ChatService::ImageCachePath(const QString &name)
{
    return UserMgr::ChatImagePath(name); //账号目录由 UserMgr 统一维护
}

QString ChatService::ImageThumbPath(const QString &name)
{
    return UserMgr::ChatImageThumbPath(name); //返回聊天气泡使用的本机图片缩略图路径。
}

QString ChatService::VideoThumbPath(const QString &name)
{
    //返回视频首帧缓存的位置，与视频本体的保存路径分开。
    return UserMgr::ResourceThumbPath(ChatMsgType::Video, name);
}

//接收方收到 4012：消息先落到会话里，本地有压缩图就直接生成缩略图显示，否则边下载边显示进度。
//群聊的 touid 为 0，改按 thread_type + thread_id 判断归属
void ChatService::HandleImageNotify(const QJsonObject &data)
{
    auto *mgr = UserMgr::GetInstance().get();
    const int sender = data.value("fromuid").toInt();
    const int receiver = data.value("touid").toInt();
    const int threadType = data.value("thread_type").toInt(1);
    const qint64 messageId = data.value("message_id").toVariant().toLongLong();
    const qint64 threadId = data.value("thread_id").toVariant().toLongLong();
    const QString name = data.value("name").toString();
    const QString msgId = data.value("msgid").toString();
    if (sender <= 0 || name.isEmpty() || threadId <= 0)
        return;

    ConversationRef conv;
    conv._thread_id = threadId;
    conv._kind = static_cast<ThreadType>(threadType);
    if (conv._kind == ThreadType::Group) {
        if (!mgr->GetGroup(threadId)) {
            //被邀请后先收到资源通知：先占位并补资料，不能让这张图丢掉
            mgr->EnsureGroup(threadId);
            GroupService::GetInstance()->RequestGroupInfo(threadId);
        }
    } else {
        if (receiver != mgr->GetUid() || !mgr->GetFriendById(sender))
            return; //不是好友的历史通知直接丢弃
        conv._peer_uid = sender;
        //对方刚建的会话可能还没同步到本机，这里补上映射
        if (mgr->ThreadId(sender) <= 0)
            mgr->SetThreadId(sender, threadId); //补上已确认的会话编号。
    }

    auto message =
        std::make_shared<TextChatData>(msgId.isEmpty() ? QString::number(messageId) : msgId,
            QString(), sender, conv._peer_uid, messageId, threadId, ChatMessageStatus::Unread);
    message->_msg_type = ChatMsgType::Image;
    message->_resource_name = name;
    message->_transferProgress = 0;
    message->_transfer_state = ResourceTransferState::Downloading;

    QSize pixel;
    const QString localName = localResourceName(sender, name);
    const QString thumb = EnsureImageThumbnail(localName, &pixel);
    if (!thumb.isEmpty()) {
        message->_imageSource = QUrl::fromLocalFile(thumb).toString();
        message->_imageWidth = pixel.width();
        message->_imageHeight = pixel.height();
        message->_local_path = ImageCachePath(localName);
        message->_transferProgress = 100; //本机已有压缩图，不需要再下载
        message->_transfer_state = ResourceTransferState::Done;
    }
    mgr->UpsertResourceMessage(conv, message);

    if (thumb.isEmpty())
        DownloadChatImage(name, sender, messageId, threadId);
}

//接收方收到 4015：只建卡片并下载视频首帧，视频/文件本体等用户点击
void ChatService::HandleResourceNotify(const QJsonObject &data)
{
    auto *mgr = UserMgr::GetInstance().get();
    const int sender = data.value("fromuid").toInt();
    const int receiver = data.value("touid").toInt();
    const int threadType = data.value("thread_type").toInt(1);
    const qint64 messageId = data.value("message_id").toVariant().toLongLong();
    const qint64 threadId = data.value("thread_id").toVariant().toLongLong();
    const QString name = data.value("name").toString();
    const QString msgId = data.value("msgid").toString();
    const int msgType = data.value("msg_type").toInt();
    const QString content = data.value("content").toString();
    if (sender <= 0 || name.isEmpty() || threadId <= 0 || (msgType != 2 && msgType != 3))
        return;

    ConversationRef conv;
    conv._thread_id = threadId;
    conv._kind = static_cast<ThreadType>(threadType);
    if (conv._kind == ThreadType::Group) {
        if (!mgr->GetGroup(threadId)) {
            mgr->EnsureGroup(threadId);
            GroupService::GetInstance()->RequestGroupInfo(threadId);
        }
    } else {
        if (receiver != mgr->GetUid() || !mgr->GetFriendById(sender))
            return;
        conv._peer_uid = sender;
        if (mgr->ThreadId(sender) <= 0)
            mgr->SetThreadId(sender, threadId); //补上已确认的会话编号。
    }

    auto message = BuildResourceMessage(sender, conv._peer_uid, messageId, threadId, msgType,
        content, name, ChatMessageStatus::Unread);
    if (!message)
        return;
    if (!msgId.isEmpty())
        message->_msg_id = msgId;
    mgr->UpsertResourceMessage(conv, message);

    if (msgType == 2 && !message->_thumb_name.isEmpty())
        ensureVideoThumb(message->_thumb_name, sender, messageId, threadId);
}

//把一次下载排进队列：同一资源只保留一个任务，实时通知插到队首。
//真正的网络请求由 pumpDownloads 按并发上限放行
QString ChatService::localResourceName(int owner, const QString &name)
{
    if (name.isEmpty() || owner == UserMgr::GetInstance()->GetUid())
        return name;
    return QString::number(owner) + QLatin1Char('-') + name;
}

void ChatService::enqueueDownload(const ChatDownload &task, bool urgent)
{
    if (task.name.isEmpty())
        return;
    if (_chat_downloads.contains(task.key()))
        return;
    for (const auto &queued : _download_queue) {
        if (queued.key() == task.key())
            return;
    }
    //同一份资源可能被多条消息引用（同一张图发两次），后到的只补消息进度
    if (urgent)
        _download_queue.prepend(task);
    else
        _download_queue.append(task); //追加到下载任务。
    pumpDownloads();
}

int ChatService::activeDownloadCount() const
{
    int active = 0;
    for (const auto &task : _chat_downloads) {
        if (!task.paused)
            ++active;
    }
    return active;
}

//按并发上限从队列取任务。登录后一次拉很多历史图片，
//同时开满会把资源连接占死，进度条也会一起乱跳
//先识别已有完整文件，再占一个下载名额。视频首帧就绪不会把视频本体标成已下载。
void ChatService::pumpDownloads()
{
    if (!FileService::GetInstance()->IsConnected())
        return;

    while (!_download_queue.isEmpty() && activeDownloadCount() < MaxConcurrentImageDownloads) {
        ChatDownload task = _download_queue.takeFirst(); //从队列头取出下一项。
        const QString localName = localResourceName(task.sender, task.name);
        if (task.path.isEmpty()) {
            task.path = task.thumb ? VideoThumbPath(localName) : ResourcePath(task.type, localName);
        }
        if (task.path.isEmpty())
            continue;

        //本机已经有完整文件：直接发布，不再走网络
        if (task.thumb) {
            if (QFileInfo::exists(task.path)) {
                UserMgr::GetInstance()->SetVideoThumb(
                    task.name, task.path, QImageReader(task.path).size(), task.sender);
                continue;
            }
        } else if (task.type == ChatMsgType::Image) {
            QSize pixel;
            const QString thumb = EnsureImageThumbnail(localName, &pixel);
            if (!thumb.isEmpty()) {
                UserMgr::GetInstance()->FinishResourceDownload(
                    task.name, ImageCachePath(localName), thumb, pixel, task.sender);
                continue;
            }
            if (QFileInfo::exists(task.path))
                QFile::remove(task.path); //无法解码的缓存留在目标位置会挡住正常下载。
        } else if (QFileInfo::exists(task.path)) {
            const qint64 size = QFileInfo(task.path).size();
            if (task.expected_size <= 0 || size == task.expected_size) {
                UserMgr::GetInstance()->FinishResourceDownload(
                    task.name, task.path, {}, {}, task.sender);
                continue;
            }
            QFile::remove(task.path); //上次中断留下的半截文件，重新下载
        }

        if (UserMgr::GetInstance()->GetDownloadFile(task.key()))
            continue; //同名头像仍在下，放弃本次任务，重连/重新登录时会再排队

        QDir().mkpath(QFileInfo(task.path).absolutePath()); //先建好保存目录，之后才能创建目标文件。
        auto info = std::make_shared<DownloadFileInfo>();
        info->_name = task.name;
        info->_request_key = task.key();
        info->_message_id = task.message_id;
        info->_client_path = task.stagingPath();
        info->_owner_uid = task.sender; //资源在发送方的目录下
        info->_seq = 1;
        UserMgr::GetInstance()->AddDownloadFile(info);

        _chat_downloads.insert(task.key(), task); //登记到下载任务。
        FileTcpMgr::GetInstance()->StartDownload(task.key()); //开始读取处于等待状态的资源任务。
    }
}

//视频首帧：与图片共用下载队列，但只更新预览，不改变视频本体的下载状态
void ChatService::ensureVideoThumb(
    const QString &thumbName, int sender, qint64 messageId, qint64 threadId)
{
    if (thumbName.isEmpty() || sender <= 0)
        return;
    ChatDownload task;
    task.name = thumbName;
    task.sender = sender;
    task.message_id = messageId;
    task.thread_id = threadId;
    task.type = ChatMsgType::Video;
    task.thumb = true; //设置缩略图资源名。
    enqueueDownload(task, false);
}

//历史消息或通知里的图片没有本地文件时排入下载队列
void ChatService::DownloadChatImage(
    const QString &name, int sender, qint64 messageId, qint64 threadId)
{
    if (name.isEmpty() || sender <= 0 || messageId <= 0)
        return;
    ChatDownload task;
    task.name = name;
    task.sender = sender;
    task.message_id = messageId;
    task.thread_id = threadId;
    task.type = ChatMsgType::Image;
    enqueueDownload(task, false);
}

//历史视频只补首帧，视频本体等用户点击
void ChatService::DownloadVideoThumb(
    const QString &thumbName, int sender, qint64 messageId, qint64 threadId)
{
    //发起独立的首帧资源查询，消息号用来定位对应的气泡。
    ensureVideoThumb(thumbName, sender, messageId, threadId);
}

//用户点击视频/文件卡片后手动开始下载
void ChatService::DownloadResource(qint64 messageId)
{
    auto message = UserMgr::GetInstance()->FindMessage(messageId);
    if (!message || !message->_resource_ready || message->_resource_name.isEmpty() ||
        (message->_msg_type != ChatMsgType::Video && message->_msg_type != ChatMsgType::File))
        return;
    if (message->_transfer_state == ResourceTransferState::Done &&
        !LocalPathForMessage(messageId).isEmpty())
        return;
    if (message->_transfer_state == ResourceTransferState::Done) {
        //本地文件被移动或删除：状态退回未下载，点击下载就是重新拉取
        UserMgr::GetInstance()->MarkResourceMissing(messageId);
        message = UserMgr::GetInstance()->FindMessage(messageId); //取出本次处理用的消息对象。
        if (!message)
            return;
    }
    if (message->_transfer_state == ResourceTransferState::Downloading ||
        message->_transfer_state == ResourceTransferState::DownloadPaused)
        return;

    ChatDownload task;
    task.name = message->_resource_name;
    task.sender = message->_from_uid;
    task.message_id = messageId;
    task.thread_id = message->_thread_id;
    task.type = message->_msg_type;
    task.expected_size = message->_file_size;
    UserMgr::GetInstance()->SetResourceState(messageId, ResourceTransferState::Downloading, 0);
    //入队时可能直接命中完整缓存。先显示等待，才能由完成回调覆盖为已下载。
    enqueueDownload(task, true);
}

void ChatService::ToggleResourceTransfer(qint64 messageId, const QString &uniqueId)
{
    auto *mgr = UserMgr::GetInstance().get();
    qint64 threadId = 0; //先给会话编号一个空值或默认状态，下面根据结果填写。
    auto message = mgr->FindMessage(messageId, &threadId);
    if (!message && !uniqueId.isEmpty())
        message = mgr->FindOwnMessage(uniqueId, &threadId);
    if (!message ||
        (message->_msg_type != ChatMsgType::Video && message->_msg_type != ChatMsgType::File))
        return;
    //会话上下文按消息号反查：暂停/继续/重试都作用在同一条消息所属的会话上
    ConversationRef conv;
    conv._thread_id = threadId;
    conv._kind = mgr->ThreadKind(threadId);
    conv._peer_uid = conv._kind == ThreadType::Private ? mgr->FriendIdByThread(threadId) : 0;
    messageId = message->_message_id; //4014 之前为 0，后面按 msgid 更新状态
    const bool isSelf = message->_from_uid == mgr->GetUid();
    const QString name = message->_resource_name;
    const QString requestKey = QString::number(message->_from_uid) + QLatin1Char(':') + name;
    const auto state = message->_transfer_state;

    if (state == ResourceTransferState::Preparing && isSelf) {
        const auto job = _media_jobs.value(message->_msg_id);
        if (job)
            job->store(true);
        return;
    }

    if (state == ResourceTransferState::Uploading && isSelf) {
        if (FileService::GetInstance()->PauseResourceUpload(message->_msg_id))
            //更新附件卡片的传输状态。
            mgr->SetResourceState(
                messageId, ResourceTransferState::UploadPaused, message->_transferProgress);
        return;
    }
    if (state == ResourceTransferState::UploadPaused && isSelf) {
        if (FileService::GetInstance()->ResumeResourceUpload(message->_msg_id))
            //更新附件卡片的传输状态。
            mgr->SetResourceState(
                messageId, ResourceTransferState::Uploading, message->_transferProgress);
        return;
    }
    if (state == ResourceTransferState::Downloading) {
        if (FileService::GetInstance()->PauseDownload(requestKey)) {
            auto it = _chat_downloads.find(requestKey);
            if (it != _chat_downloads.end())
                it->paused = true;
            //更新附件卡片的传输状态。
            mgr->SetResourceState(
                messageId, ResourceTransferState::DownloadPaused, message->_transferProgress);
            pumpDownloads(); //暂停不占并发位，让其他资源先走
        }
        return;
    }
    if (state == ResourceTransferState::DownloadPaused) {
        if (FileService::GetInstance()->ResumeDownload(requestKey)) {
            auto it = _chat_downloads.find(requestKey);
            if (it != _chat_downloads.end())
                it->paused = false;
            //更新附件卡片的传输状态。
            mgr->SetResourceState(
                messageId, ResourceTransferState::Downloading, message->_transferProgress);
        }
        return;
    }
    if (state == ResourceTransferState::Failed && isSelf && !message->_local_path.isEmpty()) {
        if (message->_message_id > 0) {
            //消息已经落库，只是资源没传完：重新走上传，服务端最后一片写完后仍会通知对方
            mgr->UpdateChatMessage(conv, message->_msg_id, messageId, ChatMessageStatus::Sending);
            //更新附件卡片的传输状态。
            mgr->SetResourceState(messageId, ResourceTransferState::Uploading, 0);
            FileService::GetInstance()->UploadChatResource(name, message->_local_path,
                message->_resource_md5, messageId, conv._peer_uid, conv._thread_id,
                static_cast<int>(conv._kind), message->_msg_id);
        } else {
            //4014 就没成功，服务端没有这条消息：补发一次 4013，回执里再拿消息 ID
            PendingResource resource;
            resource.type = message->_msg_type;
            resource.conv = conv;
            resource.path = message->_local_path;
            resource.name = name;
            resource.md5 = message->_resource_md5;
            resource.file_name = message->_file_name;
            resource.file_size = message->_file_size;
            resource.thumb_name = message->_thumb_name;
            resource.unique_id = message->_msg_id;
            _pending_resources.insert(resource.unique_id, resource); //登记到待上传任务表。
            mgr->UpdateChatMessage(conv, message->_msg_id, 0, ChatMessageStatus::Sending);
            mgr->SetUploadState(conv, message->_msg_id, ResourceTransferState::Preparing, 0);
            sendResourceRequest(resource);
        }
        return;
    }
    DownloadResource(messageId); //未下载/失败时点击即开始或重试
}

//登录或重连后：图片补齐完整资源，视频只补首帧；文件与视频本体不自动下载。
//单聊与群聊共用同一套消息结构，遍历时只按 thread 处理，不区分会话类型
void ChatService::RetryImageDownloads()
{
    if (!FileService::GetInstance()->IsConnected())
        return;
    auto *mgr = UserMgr::GetInstance().get();
    auto scan = [](const std::shared_ptr<ChatThreadData> &thread) {
        if (!thread)
            return;
        for (const auto &message : thread->_chat_msgs) {
            if (!message || message->_recalled || !message->_resource_ready ||
                message->_resource_name.isEmpty())
                continue;
            if (message->_msg_type == ChatMsgType::Image && message->_imageSource.isEmpty()) {
                ChatService::GetInstance()->DownloadChatImage(message->_resource_name,
                    message->_from_uid, message->_message_id, thread->_thread_id);
            } else if (message->_msg_type == ChatMsgType::Video &&
                       message->_imageSource.isEmpty() && !message->_thumb_name.isEmpty()) {
                ChatService::GetInstance()->DownloadVideoThumb(message->_thumb_name,
                    message->_from_uid, message->_message_id, thread->_thread_id);
            }
        }
    };
    const int friend_count = mgr->FriendCount();
    for (int i = 0; i < friend_count; ++i) {
        auto friend_info = mgr->FriendAt(i);
        if (friend_info)
            scan(friend_info->_chat_thread);
    }
    const int group_count = mgr->GroupCount();
    for (int i = 0; i < group_count; ++i) {
        auto group = mgr->GroupAt(i);
        if (group)
            scan(group->_chat_thread);
    }
    pumpDownloads(); //队列里可能已经有等待中的任务
}

bool ChatService::ParseResourceMeta(
    const QString &content, QString *fileName, qint64 *size, QString *thumb, QString *resource)
{
    const QJsonDocument document = QJsonDocument::fromJson(content.toUtf8());
    if (!document.isObject())
        return false;
    const QJsonObject object = document.object();
    if (fileName)
        *fileName = object.value("name").toString();
    if (size)
        *size = object.value("size").toVariant().toLongLong();
    if (thumb)
        *thumb = object.value("thumb").toString();
    if (resource)
        *resource = object.value("resource").toString();
    return true;
}

std::shared_ptr<TextChatData> ChatService::BuildResourceMessage(int from, int to, qint64 messageId,
    qint64 threadId, int msgType, const QString &content, const QString &resourceName,
    ChatMessageStatus status)
{
    if (msgType != 2 && msgType != 3)
        return {};
    QString fileName;
    qint64 size = 0;
    QString thumb;
    QString resource = resourceName;
    ParseResourceMeta(content, &fileName, &size, &thumb, &resource);

    auto message = std::make_shared<TextChatData>(
        QString::number(messageId), QString(), from, to, messageId, threadId, status);
    message->_msg_type = msgType == 2 ? ChatMsgType::Video : ChatMsgType::File;
    message->_resource_name = resource;
    message->_file_name = fileName.isEmpty() ? resource : fileName;
    message->_file_size = size;
    message->_thumb_name = thumb;
    message->_transfer_state = ResourceTransferState::None;
    message->_transferProgress = -1;
    return message;
}

//按本地文件补齐显示状态：只改显示字段，不动服务端事实。
//库里不存本地路径与传输进度，读回来时按资源名重新推导，换机器也不会读到失效路径
//资源就绪需要同时考虑服务端状态与磁盘文件。缺文件时卡片继续提供下载入口。
void ChatService::hydrateLocal(const std::shared_ptr<TextChatData> &message)
{
    if (!message)
        return;
    switch (message->_msg_type) {
    case ChatMsgType::Image: {
        if (message->_resource_name.isEmpty())
            break;
        QSize pixel;
        const QString thumb = EnsureImageThumbnail(
            localResourceName(message->_from_uid, message->_resource_name), &pixel);
        if (!thumb.isEmpty()) {
            message->_imageSource = QUrl::fromLocalFile(thumb).toString();
            message->_imageWidth = pixel.width();
            message->_imageHeight = pixel.height();
            message->_local_path =
                ImageCachePath(localResourceName(message->_from_uid, message->_resource_name));
            message->_transferProgress = 100;
            message->_transfer_state = ResourceTransferState::Done;
        } else if (message->_message_id > 0 && message->_resource_ready) {
            //还没回执的本地图不下载：那条消息的资源可能仍在输入区待上传
            message->_transferProgress = 0;
            message->_transfer_state = ResourceTransferState::Downloading;
            DownloadChatImage(message->_resource_name, message->_from_uid, message->_message_id,
                message->_thread_id);
        }
        break;
    }
    case ChatMsgType::Video: {
        const QString local = ResourcePath(
            ChatMsgType::Video, localResourceName(message->_from_uid, message->_resource_name));
        if (QFileInfo::exists(local)) {
            message->_local_path = local;
            message->_transferProgress = 100;
            message->_transfer_state = ResourceTransferState::Done;
        }
        if (message->_thumb_name.isEmpty())
            break;
        const QString thumb =
            VideoThumbPath(localResourceName(message->_from_uid, message->_thumb_name));
        if (QFileInfo::exists(thumb)) {
            message->_imageSource = QUrl::fromLocalFile(thumb).toString();
            const QSize pixel = QImageReader(thumb).size();
            message->_imageWidth = pixel.width();
            message->_imageHeight = pixel.height();
        } else if (message->_message_id > 0 && message->_resource_ready) {
            DownloadVideoThumb(message->_thumb_name, message->_from_uid, message->_message_id,
                message->_thread_id);
        }
        break;
    }
    case ChatMsgType::File: {
        const QString local = ResourcePath(
            ChatMsgType::File, localResourceName(message->_from_uid, message->_resource_name));
        if (QFileInfo::exists(local)) {
            message->_local_path = local;
            message->_transferProgress = 100;
            message->_transfer_state = ResourceTransferState::Done;
        }
        break;
    }
    default:
        break;
    }
}

//清掉本账号已下载的聊天资源。数据库里的消息不动，重新打开会话时按需重新下载
void ChatService::ClearMediaCache()
{
    //这里只回收当前账号的附件缓存。消息预览仍能从本机记录恢复。
    const QString root = UserMgr::AccountRootPath();
    if (root.isEmpty())
        return;
    const QStringList folders = {
        QStringLiteral("images"), QStringLiteral("videos"), QStringLiteral("files")};
    for (const QString &name : folders) {
        QDir dir(QDir(root).filePath(name));
        if (dir.exists())
            dir.removeRecursively();
    }
    UserMgr::GetInstance()->ForgetActiveResources();
}

QString ChatService::LocalPathForMessage(qint64 messageId)
{
    auto message = UserMgr::GetInstance()->FindMessage(messageId);
    if (!message)
        return {};
    if (!message->_local_path.isEmpty() && QFileInfo::exists(message->_local_path))
        return message->_local_path;
    if (message->_resource_name.isEmpty())
        return {};
    const QString path = ResourcePath(
        message->_msg_type, localResourceName(message->_from_uid, message->_resource_name));
    return QFileInfo::exists(path) ? path : QString();
}
