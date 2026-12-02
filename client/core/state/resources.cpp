#include "chatdata.h"
#include "core/store/localstore.h"
#include "network/types.h"
#include "network/transferdata.h"
#include "protocol/Protocol.h"
#include "usermgr.h"

#include <memory>
#include <mutex>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QList>
#include <QSet>
#include <QSize>
#include <QString>
#include <QUrl>
#include <QVariantMap>
#include <utility>

//好友头像同样按登录账号隔离，避免换账号后读到上一个账号下载的缓存

//发送进度按任务定位，接收文件按所有者和资源名定位，避免同内容或同名文件相互覆盖。

QString UserMgr::ResourceCachePath(int ownerUid, const QString &name)
{
    if (ownerUid <= 0 || name.isEmpty())
        return {};

    const QString account = AccountRootPath();
    if (account.isEmpty())
        return {};

    const QString safeName = QFileInfo(name).fileName();
    if (safeName.isEmpty())
        return {};
    //按当前平台的路径规则生成本机文件位置。
    return QDir(account).filePath(QStringLiteral("contacts/%1/%2").arg(ownerUid).arg(safeName));
}

//图片、视频、文件各占一个目录；资源名已经是 <md5>.<ext>，这里只做文件名安全处理
QString UserMgr::ResourcePath(ChatMsgType type, const QString &name)
{
    if (name.isEmpty() || type == ChatMsgType::Text)
        return {};
    const QString account = AccountRootPath();
    if (account.isEmpty())
        return {};
    const QString safeName = QFileInfo(name).fileName();
    if (safeName.isEmpty())
        return {};

    QString folder;
    switch (type) {
    case ChatMsgType::Image:
        folder = QStringLiteral("images");
        break;
    case ChatMsgType::Video:
        folder = QStringLiteral("videos");
        break;
    case ChatMsgType::File:
        folder = QStringLiteral("files");
        break;
    default:
        folder = QStringLiteral("files");
        break;
    }
    //按当前平台的路径规则生成本机文件位置。
    return QDir(account).filePath(folder + QLatin1Char('/') + safeName);
}

//图片缩略图由本机压缩图生成；视频首帧是发送方上传的独立资源，按原资源名缓存
QString UserMgr::ResourceThumbPath(ChatMsgType type, const QString &name)
{
    if (name.isEmpty())
        return {};
    const QString account = AccountRootPath();
    if (account.isEmpty())
        return {};
    const QString safeName = QFileInfo(name).fileName();
    if (safeName.isEmpty())
        return {};

    if (type == ChatMsgType::Image) {
        const QString base = QFileInfo(name).completeBaseName();
        if (base.isEmpty())
            return {};
        //按当前平台的路径规则生成本机文件位置。
        return QDir(account).filePath(QStringLiteral("images/thumbs/%1_thumb.jpg").arg(base));
    }
    if (type == ChatMsgType::Video)
        //按当前平台的路径规则生成本机文件位置。
        return QDir(account).filePath(QStringLiteral("videos/thumbs/") + safeName);
    return {};
}

QString UserMgr::ChatImagePath(const QString &name)
{
    return ResourcePath(ChatMsgType::Image, name); //点开大图直接读这张压缩图
}

QString UserMgr::ChatImageThumbPath(const QString &name)
{
    return ResourceThumbPath(ChatMsgType::Image, name); //图片缩略图仍放在当前账号资源根目录下。
}

QString UserMgr::PendingImageDir()
{
    const QString account = AccountRootPath();
    if (account.isEmpty())
        return {};
    //按当前平台的路径规则生成本机文件位置。
    return QDir(account).filePath(QStringLiteral("images/pending"));
}

//只回收没有草稿引用的临时图片。
void UserMgr::CleanPendingImages()
{
    const QString dir = PendingImageDir();
    const auto store = LocalStore::GetInstance();
    if (dir.isEmpty() || !store->IsOpen())
        return;
    QDir pending(dir);
    if (!pending.exists())
        return;
    QSet<QString> retained;
    for (const auto &thread : store->LoadThreads()) {
        if (!thread.draft.startsWith(QLatin1Char('{')))
            continue;
        const auto draft = QJsonDocument::fromJson(thread.draft.toUtf8()).toVariant().toMap();
        const auto images = draft.value("images").toMap();
        for (const auto &value : images)
            retained.insert(QDir::cleanPath(value.toMap().value("path").toString()));
    }
    const auto files = pending.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    for (const auto &info : files)
        if (!retained.contains(info.absoluteFilePath()))
            QFile::remove(info.absoluteFilePath());
}

void UserMgr::AddUploadFile(std::shared_ptr<UploadFileInfo> info)
{
    if (!info || info->_upload_key.isEmpty())
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    _uploads[info->_upload_key] = std::move(info); //回包按md5查，重复上传覆盖旧状态
}

std::shared_ptr<UploadFileInfo> UserMgr::GetUploadFile(const QString &md5)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _uploads.value(md5);
}

void UserMgr::RemoveUploadFile(const QString &md5)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    _uploads.remove(md5); //按键移除上传任务表。
    if (_uploads.isEmpty())
        _upload_paused = false; //没有在途任务，暂停标志复位
}

//资源连接断开时聊天资源已经发不出去，把记录整体取走，由 FileService 逐条标记失败
QList<std::shared_ptr<UploadFileInfo>> UserMgr::TakeResourceUploads()
{
    QList<std::shared_ptr<UploadFileInfo>> resources;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    for (auto it = _uploads.begin(); it != _uploads.end();) {
        if (it.value() && it.value()->_req_id == ID_UPLOAD_FILE_REQ) {
            resources.append(it.value());
            it = _uploads.erase(it);
        } else {
            ++it;
        }
    }
    if (_uploads.isEmpty())
        _upload_paused = false;
    return resources;
}

void UserMgr::SetUploadPaused(bool paused)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    _upload_paused = paused; //只改标志，已在途的分片仍会回包
}

bool UserMgr::UploadPaused() const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _upload_paused;
}

void UserMgr::AddDownloadFile(std::shared_ptr<DownloadFileInfo> info)
{
    if (!info || info->_name.isEmpty())
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    //同名资源只下载一次
    _downloads[info->_request_key.isEmpty() ? info->_name : info->_request_key] = std::move(info);
}

std::shared_ptr<DownloadFileInfo> UserMgr::GetDownloadFile(const QString &name)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _downloads.value(name);
}

void UserMgr::RemoveDownloadFile(const QString &name)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    _downloads.remove(name); //完成或失败都必须移除，否则同名资源不会再重试
}

//媒体缓存被清空后，当前窗口里的图片/视频不能再指向已经不存在的文件
void UserMgr::ForgetActiveResources()
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    //用消息窗口所属会话，而不是"正在看"：窗口可能已经失焦或在设置页
    const qint64 open_thread = _window_thread > 0 ? _window_thread : _active_thread;
    if (open_thread <= 0)
        return;
    auto data = findThreadData(open_thread);
    if (!data)
        return;
    for (const auto &message : data->_chat_msgs) {
        if (!message || message->_msg_type == ChatMsgType::Text ||
            message->_msg_type == ChatMsgType::System)
            continue;
        message->_imageSource.clear();
        message->_local_path.clear(); //清空文件路径。
        message->_imageWidth = 0; //重置消息标识。
        message->_imageHeight = 0;
        message->_transferProgress = -1;
        message->_transfer_state = ResourceTransferState::None;
    }
    emit ConversationChanged(open_thread, FriendIdByThread(open_thread));
}

//资源上传是异步的：网络线程按资源名回推进度，同一资源可能被多条消息引用，
//所以遍历所有会话一次性更新，再按会话逐个通知模型
void UserMgr::UpdateUploadProgress(const QString &uniqueId, qint64 trans, qint64 total)
{
    if (uniqueId.isEmpty())
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto update = [&](const std::shared_ptr<ChatThreadData> &thread, int peer) {
        if (!thread)
            return;
        bool changed = false;
        for (const auto &message : thread->_chat_msgs) {
            if (!message || message->_msg_id != uniqueId)
                continue;
            //只推进还在发送中的消息；同内容的旧消息已经完成，不能被这次上传重新改成发送中
            if (message->_status != ChatMessageStatus::Sending)
                continue;
            const qint64 percent = total > 0 ? trans * 100 / total : 0;
            message->_transferProgress = static_cast<int>(qBound<qint64>(0LL, percent, 100LL));
            if (message->_transfer_state == ResourceTransferState::Preparing)
                message->_transfer_state = ResourceTransferState::Uploading;
            changed = true;
        }
        if (changed)
            emit ConversationChanged(thread->_thread_id, peer);
    };
    for (const auto &info : _friend_list)
        if (info)
            update(info->_chat_thread, info->_uid);
    for (const auto &group : _group_list)
        if (group)
            update(group->_chat_thread, 0);
}

void UserMgr::FinishResourceUpload(const QString &uniqueId)
{
    if (uniqueId.isEmpty())
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto update = [&](const std::shared_ptr<ChatThreadData> &thread, int peer) {
        if (!thread)
            return;
        bool changed = false;
        for (const auto &message : thread->_chat_msgs) {
            if (!message || message->_msg_id != uniqueId ||
                message->_status != ChatMessageStatus::Sending)
                continue;
            message->_transferProgress = 100;
            message->_transfer_state = ResourceTransferState::Done;
            message->_status = ChatMessageStatus::Sent;
            message->_resource_ready = true;
            changed = true;
        }
        if (changed)
            emit ConversationChanged(thread->_thread_id, peer);
    };
    for (const auto &info : _friend_list)
        if (info)
            update(info->_chat_thread, info->_uid);
    for (const auto &group : _group_list)
        if (group)
            update(group->_chat_thread, 0);
}

void UserMgr::FailResourceUpload(const QString &uniqueId)
{
    if (uniqueId.isEmpty())
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto update = [&](const std::shared_ptr<ChatThreadData> &thread, int peer) {
        if (!thread)
            return;
        bool changed = false;
        for (const auto &message : thread->_chat_msgs) {
            if (!message || message->_msg_id != uniqueId ||
                message->_status != ChatMessageStatus::Sending)
                continue;
            message->_transferProgress = -1;
            message->_transfer_state = ResourceTransferState::Failed;
            message->_status = ChatMessageStatus::Failed;
            changed = true;
        }
        if (changed)
            emit ConversationChanged(thread->_thread_id, peer);
    };
    for (const auto &info : _friend_list)
        if (info)
            update(info->_chat_thread, info->_uid);
    for (const auto &group : _group_list)
        if (group)
            update(group->_chat_thread, 0);
}

std::shared_ptr<UploadFileInfo> UserMgr::GetUploadFileByMessage(const QString &uniqueId) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    for (auto it = _uploads.cbegin(); it != _uploads.cend(); ++it) {
        if (it.value() && it.value()->_unique_id == uniqueId)
            return it.value();
    }
    return {};
}

//接收方收到资源通知：历史里可能已经有同一 msgid 的消息，只补齐字段，不重复插入
void UserMgr::UpsertResourceMessage(
    const ConversationRef &conv, std::shared_ptr<TextChatData> message)
{
    if (!message)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    std::shared_ptr<ChatThreadData> thread;
    ThreadType kind = ThreadType::Private;
    if (!resolveConversation(conv, thread, kind) || !thread)
        return;

    for (auto &existing : thread->_chat_msgs) {
        if (!existing || existing->_msg_id != message->_msg_id)
            continue;
        if (existing->_recalled)
            return;
        if (message->_message_id > 0)
            existing->_message_id = message->_message_id;
        if (message->_thread_id > 0)
            existing->_thread_id = message->_thread_id;
        existing->_msg_type = message->_msg_type;
        existing->_resource_name = message->_resource_name;
        existing->_resource_md5 = message->_resource_md5;
        existing->_resource_ready = true;
        existing->_file_name = message->_file_name;
        existing->_file_size = message->_file_size;
        existing->_thumb_name = message->_thumb_name;
        if (!message->_imageSource.isEmpty()) {
            existing->_imageSource = message->_imageSource;
            existing->_imageWidth = message->_imageWidth;
            existing->_imageHeight = message->_imageHeight;
        }
        if (!message->_local_path.isEmpty())
            existing->_local_path = message->_local_path;
        //已经下载/上传完成的消息不能被一条迟到通知降级回未开始
        if (existing->_transfer_state != ResourceTransferState::Done) {
            existing->_transfer_state = message->_transfer_state;
            existing->_transferProgress = message->_transferProgress;
        }
        AppendChatMsgs(conv, {existing});
        return;
    }
    AppendChatMsgs(conv, {message});
}

//下载进度只更新还没有完成的资源消息，已经显示出来的图片不再回退
void UserMgr::UpdateDownloadProgress(
    const QString &resource_name, qint64 current, qint64 total, int owner_uid)
{
    if (resource_name.isEmpty())
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto update = [&](const std::shared_ptr<ChatThreadData> &thread, int peer) {
        if (!thread)
            return;
        bool changed = false;
        for (const auto &message : thread->_chat_msgs) {
            if (!message || message->_recalled || message->_resource_name != resource_name ||
                (owner_uid > 0 && message->_from_uid != owner_uid))
                continue;
            if (message->_transfer_state == ResourceTransferState::Done)
                continue;
            const qint64 percent = total > 0 ? current * 100 / total : 0;
            message->_transferProgress = static_cast<int>(qBound<qint64>(0LL, percent, 100LL));
            if (message->_transfer_state != ResourceTransferState::DownloadPaused)
                message->_transfer_state = ResourceTransferState::Downloading;
            changed = true;
        }
        if (changed)
            emit ConversationChanged(thread->_thread_id, peer);
    };
    for (const auto &info : _friend_list)
        if (info)
            update(info->_chat_thread, info->_uid);
    for (const auto &group : _group_list)
        if (group)
            update(group->_chat_thread, 0);
}

//下载完成：图片把气泡换成缩略图；视频/文件只记录完整资源位置与完成状态
void UserMgr::FinishResourceDownload(const QString &resource_name, const QString &local_path,
    const QString &display_path, const QSize &pixel_size, int owner_uid)
{
    if (resource_name.isEmpty())
        return;
    const QString url =
        display_path.isEmpty() ? QString() : QUrl::fromLocalFile(display_path).toString();
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto update = [&](const std::shared_ptr<ChatThreadData> &thread, int peer) {
        if (!thread)
            return;
        bool changed = false;
        for (const auto &message : thread->_chat_msgs) {
            if (!message || message->_recalled || message->_resource_name != resource_name ||
                (owner_uid > 0 && message->_from_uid != owner_uid))
                continue;
            if (!local_path.isEmpty())
                message->_local_path = local_path;
            if (!url.isEmpty()) {
                message->_imageSource = url;
                message->_imageWidth = pixel_size.width();
                message->_imageHeight = pixel_size.height();
            }
            message->_transferProgress = 100;
            message->_transfer_state = ResourceTransferState::Done;
            changed = true;
        }
        if (changed)
            emit ConversationChanged(thread->_thread_id, peer);
    };
    for (const auto &info : _friend_list)
        if (info)
            update(info->_chat_thread, info->_uid);
    for (const auto &group : _group_list)
        if (group)
            update(group->_chat_thread, 0);
}

void UserMgr::FailResourceDownload(const QString &resource_name, int owner_uid)
{
    if (resource_name.isEmpty())
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto update = [&](const std::shared_ptr<ChatThreadData> &thread, int peer) {
        if (!thread)
            return;
        bool changed = false;
        for (const auto &message : thread->_chat_msgs) {
            if (!message || message->_recalled || message->_resource_name != resource_name ||
                (owner_uid > 0 && message->_from_uid != owner_uid))
                continue;
            if (message->_transfer_state == ResourceTransferState::Done)
                continue;
            message->_transferProgress = -1;
            message->_transfer_state = ResourceTransferState::Failed;
            changed = true;
        }
        if (changed)
            emit ConversationChanged(thread->_thread_id, peer);
    };
    for (const auto &info : _friend_list)
        if (info)
            update(info->_chat_thread, info->_uid);
    for (const auto &group : _group_list)
        if (group)
            update(group->_chat_thread, 0);
}

//视频首帧是独立资源：下载完成后只换预览，视频本体仍等用户点击下载
void UserMgr::SetVideoThumb(
    const QString &thumb_name, const QString &local_path, const QSize &pixel_size, int owner_uid)
{
    if (thumb_name.isEmpty() || local_path.isEmpty())
        return;
    const QString url = QUrl::fromLocalFile(local_path).toString();
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto update = [&](const std::shared_ptr<ChatThreadData> &thread, int peer) {
        if (!thread)
            return;
        bool changed = false;
        for (const auto &message : thread->_chat_msgs) {
            if (!message || message->_msg_type != ChatMsgType::Video ||
                message->_thumb_name != thumb_name)
                continue;
            message->_imageSource = url;
            message->_imageWidth = pixel_size.width();
            message->_imageHeight = pixel_size.height();
            changed = true;
        }
        if (changed)
            emit ConversationChanged(thread->_thread_id, peer);
    };
    for (const auto &info : _friend_list)
        if (info)
            update(info->_chat_thread, info->_uid);
    for (const auto &group : _group_list)
        if (group)
            update(group->_chat_thread, 0);
}

void UserMgr::SetResourceState(qint64 message_id, ResourceTransferState state, int progress)
{
    if (message_id <= 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    for (const auto &info : _friend_list) {
        if (!info)
            continue;
        for (const auto &message : info->_chat_thread->_chat_msgs) {
            if (!message || message->_message_id != message_id)
                continue;
            message->_transfer_state = state;
            message->_transferProgress = progress;
            emit ConversationChanged(info->_chat_thread->_thread_id, info->_uid);
            return;
        }
    }
    for (const auto &group : _group_list) {
        if (!group)
            continue;
        for (const auto &message : group->_chat_thread->_chat_msgs) {
            if (!message || message->_message_id != message_id)
                continue;
            message->_transfer_state = state;
            message->_transferProgress = progress;
            emit ConversationChanged(group->_thread_id, 0);
            return;
        }
    }
}

void UserMgr::SetUploadState(
    const ConversationRef &conv, const QString &msg_id, ResourceTransferState state, int progress)
{
    if (msg_id.isEmpty())
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    std::shared_ptr<ChatThreadData> thread;
    ThreadType kind = ThreadType::Private;
    if (!resolveConversation(conv, thread, kind) || !thread)
        return;
    for (const auto &message : thread->_chat_msgs) {
        if (!message || message->_msg_id != msg_id)
            continue;
        message->_transfer_state = state;
        message->_transferProgress = progress;
        emit ConversationChanged(thread->_thread_id, conv._peer_uid);
        return;
    }
}

void UserMgr::SetLocalVideoThumb(const ConversationRef &conv, const QString &msg_id,
    const QString &local_path, const QSize &pixel_size)
{
    if (msg_id.isEmpty() || local_path.isEmpty())
        return;
    const QString url = QUrl::fromLocalFile(local_path).toString();
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    std::shared_ptr<ChatThreadData> thread;
    ThreadType kind = ThreadType::Private;
    if (!resolveConversation(conv, thread, kind) || !thread)
        return;
    for (const auto &message : thread->_chat_msgs) {
        if (!message || message->_msg_id != msg_id)
            continue;
        message->_imageSource = url;
        message->_imageWidth = pixel_size.width();
        message->_imageHeight = pixel_size.height();
        emit ConversationChanged(thread->_thread_id, conv._peer_uid);
        return;
    }
}

//本地文件被移动/改名后，消息不能继续显示“已下载”；退回未下载让用户重新拉取
void UserMgr::MarkResourceMissing(qint64 message_id)
{
    if (message_id <= 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto touch = [&](const std::shared_ptr<ChatThreadData> &thread, int peer) {
        if (!thread)
            return false;
        for (const auto &message : thread->_chat_msgs) {
            if (!message || message->_message_id != message_id)
                continue;
            message->_local_path.clear(); //清空文件路径。
            message->_transfer_state = ResourceTransferState::None;
            message->_transferProgress = -1;
            emit ConversationChanged(thread->_thread_id, peer);
            return true;
        }
        return false;
    };
    for (const auto &info : _friend_list)
        if (info && touch(info->_chat_thread, info->_uid))
            return;
    for (const auto &group : _group_list)
        if (group && touch(group->_chat_thread, 0))
            return;
}
