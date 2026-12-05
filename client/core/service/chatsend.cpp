#include "chatservice.h"

#include "core/log.h"
#include "core/videothumbnail.h"
#include "core/service/fileservice.h"
#include "core/service/sessionservice.h"
#include "core/state/chatdata.h"
#include "core/state/usermgr.h"
#include "network/types.h"
#include "network/tcpmgr.h"
#include "protocol/Protocol.h"

#include <memory>
#include <QBuffer>
#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QObject>
#include <QPainter>
#include <QSaveFile>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QTemporaryFile>
#include <QTimer>
#include <QUrl>
#include <QUuid>

//消息的本机占位先让界面看见；服务端编号由回执补齐，附件本体按类型随后传输。

namespace {
constexpr int ThumbMaxWidth = 480; //与 ComposerBridge 的图片缩略图尺寸保持一致
constexpr int ThumbMaxHeight = 360;
constexpr int ThumbQuality = 86;
constexpr int VideoThumbMaxWidth = 480; //视频首帧按 16:9 准备，卡片里再等比缩放
constexpr int VideoThumbMaxHeight = 270;
constexpr int VideoThumbQuality = 82;
constexpr int MaxSuffixLength = 12;

//资源名后缀只取安全字符，避免拼出带路径的文件名
QString resourceSuffix(const QString &path)
{
    //用本机文件后缀保存类型信息；无可用后缀时按普通二进制文件处理。
    QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix.isEmpty() || suffix.size() > MaxSuffixLength)
        return QStringLiteral("bin");
    for (const QChar ch : suffix) {
        if (!ch.isLetterOrNumber())
            return QStringLiteral("bin");
    }
    return suffix;
}

//资源名始终含上传者与内容标识，界面原文件名独立保存。
QString resourceName(int uid, const QString &digest, const QString &suffix)
{
    //服务端资源名由所有者、内容摘要与后缀组成。
    return QString::number(uid) + QLatin1Char('-') + digest + QLatin1Char('.') + suffix;
}

//大视频不能整体读进内存，按流计算 md5
QString fileMd5(const QString &path)
{
    QFile file(path); //逐段读取本地文件计算摘要，文件内容不用一次装进内存。
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Md5);
    if (!hash.addData(&file))
        return {};
    return QString::fromLatin1(hash.result().toHex());
}

//视频首帧统一存 JPEG；透明通道对视频帧没有意义
QByteArray encodeVideoThumb(const QImage &source)
{
    QImage image = source; //先把首帧压到预览尺寸，再用它生成上传字节。
    if (image.width() > VideoThumbMaxWidth || image.height() > VideoThumbMaxHeight)
        image = image.scaled(
            VideoThumbMaxWidth, VideoThumbMaxHeight, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly))
        return {};
    return image.save(&buffer, "JPG", VideoThumbQuality) ? bytes : QByteArray();
}

//会话是否可发：单聊要求好友仍在，群聊要求本地有群对象。
//单聊顺带触发 4001 建会话，群聊的 thread_id 在入群时就已确定
bool ensureConversation(const ConversationRef &conv)
{
    auto *mgr = UserMgr::GetInstance().get();
    if (!SessionService::GetInstance()->isReady())
        return false;
    if (conv._kind == ThreadType::Group) {
        if (conv._thread_id <= 0)
            return false;
        //已离开的群只能看历史：服务端已经把我移出成员表，发出去也会被拒
        auto group = mgr->GetGroup(conv._thread_id);
        return group && group->_left_state == 0;
    }
    const auto peer = mgr->GetFriendById(conv._peer_uid);
    if (!peer || peer->isAccountClosed())
        return false;
    ChatService::GetInstance()->ensurePrivateChat(conv._peer_uid);
    return true;
}

//发送帧的公共字段：群聊的 touid 固定 0，thread_id 与 thread_type 决定服务端写哪张表
void fillConversationFrame(QJsonObject &frame, const ConversationRef &conv)
{
    frame["fromuid"] = UserMgr::GetInstance()->GetUid();
    frame["touid"] = conv._peer_uid;
    frame["thread_id"] = QJsonValue::fromVariant(conv._thread_id);
    frame["thread_type"] = static_cast<int>(conv._kind);
}
}

//打开会话：只有登录就绪、会话不存在且没有在途请求时才发 4001，
//避免连续点同一个好友时重复建 thread
void ChatService::ensurePrivateChat(int uid)
{
    auto *mgr = UserMgr::GetInstance().get();
    const auto peer = mgr->GetFriendById(uid);
    if (!SessionService::GetInstance()->isReady() || uid <= 0 || mgr->ThreadId(uid) > 0 ||
        mgr->HasPendingPrivateChat(uid) || (peer && peer->isAccountClosed()))
        return;
    mgr->MarkPrivateChatPending(uid, true);
    QJsonObject request{{"fromuid", mgr->GetUid()}, {"touid", uid}};
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_CREATE_PRIVATE_CHAT_REQ, QJsonDocument(request).toJson(QJsonDocument::Compact));
}

//发送文本：先落一条本地待确认消息，再按服务端帧上限拆分发送。
//返回 true 只代表已交给网络层，不代表对方收到
bool ChatService::sendText(const ConversationRef &conv, const QString &text,
    const QStringList &mentions, int type, const QString &retryId)
{
    auto *mgr = UserMgr::GetInstance().get();
    if (!ensureConversation(conv))
        return false;
    if (text.isEmpty())
        return true;

    const int from = mgr->GetUid();
    qsizetype offset = 0;
    while (offset < text.size()) {
        const QString msgId = retryId.isEmpty() ? QUuid::createUuid().toString() : retryId;
        QJsonObject frame;
        fillConversationFrame(frame, conv);
        //@ 名单只对群聊有意义；长文本拆成多帧时每帧都带，服务端按消息各存一份
        QJsonArray mention_array;
        for (const QString &uid : mentions) {
            bool ok = false;
            const int value = uid.toInt(&ok);
            if (ok && value > 0)
                mention_array.append(value);
        }
        if (!mention_array.isEmpty())
            frame["mentions"] = mention_array;
        const auto encode = [&](const QString &content) {
            QJsonObject item{{"msgid", msgId}, {"content", content}};
            if (type != 0)
                item["type"] = type;
            frame["text_array"] = QJsonArray{item};
            return QJsonDocument(frame).toJson(QJsonDocument::Compact);
        };
        const qsizetype remaining = text.size() - offset;
        qsizetype length = qMin<qsizetype>(remaining, 7000); //把长度限制在可用范围内。
        QByteArray payload = encode(text.mid(offset, length));
        if (payload.size() > 7000 || length < remaining) {
            qsizetype low = 0;
            qsizetype high = length;
            while (low < high) {
                const auto middle = low + (high - low + 1) / 2;
                if (encode(text.mid(offset, middle)).size() <= 7000)
                    low = middle;
                else
                    high = middle - 1;
            }
            length = low;
            if (length > 0 && length < remaining &&
                text.at(offset + length - 1).isHighSurrogate() &&
                text.at(offset + length).isLowSurrogate())
                --length;
            if (length == 0 || (length < remaining && (!retryId.isEmpty() || type != 0)))
                return false;
            payload = encode(text.mid(offset, length));
        }
        const QString content = text.mid(offset, length);
        offset += length;

        emit TcpMgr::GetInstance()->sig_send_data(ReqId::ID_TEXT_CHAT_MSG_REQ, payload);
        auto pending = std::make_shared<TextChatData>(
            msgId, content, from, conv._peer_uid, 0, conv._thread_id, ChatMessageStatus::Sending);
        if (type == static_cast<int>(ChatMsgType::MergeRecord))
            pending->_msg_type = ChatMsgType::MergeRecord;
        //先按本机时间占位，回执带回服务端时间后原地覆盖，避免发送中这一行没有时间
        pending->_mentions = mentions;
        pending->_time = QDateTime::currentSecsSinceEpoch();
        mgr->AppendChatMsgs(conv, {pending});
        StartSendTimeout(conv, msgId);
    }
    return true;
}

//发出后等回执的兜底：网络半死（连着但不通）时心跳不一定立刻断，
//用 10 秒超时把消息标失败，比让用户盯着"发送中"更好
//等待期结束时仍未确认的消息转为失败，让同一个输入内容可以重新发送。
void ChatService::StartSendTimeout(const ConversationRef &conv, const QString &msgId)
{
    QTimer::singleShot(
        10000, [conv, msgId] { UserMgr::GetInstance()->MarkMessageFailed(conv, msgId); });
}

//重发失败消息：先取出内容与本地文件，删掉旧记录，再走一遍正常的发送流程。
//附件重发使用完整的本机资源。缩略图只供气泡显示，不能替代图片正文。
bool ChatService::RetryMessage(const ConversationRef &conv, const QString &msgId)
{
    auto *mgr = UserMgr::GetInstance().get();
    //按客户端 msgid 全局查找：会话还没拿到 thread_id 时也能定位到这条占位消息
    auto target = mgr->FindOwnMessage(msgId);
    if (!target || target->_status != ChatMessageStatus::Failed || target->_recalled)
        return false;

    const ChatMsgType type = target->_msg_type;
    const QString text = target->_msg_content;
    const QString thumb = target->_imageSource;
    const QString local = target->_local_path;
    const QString fileName = target->_file_name;
    const qint64 fileSize = target->_file_size;
    const int width = target->_imageWidth;
    const int height = target->_imageHeight;

    if (type == ChatMsgType::Text || type == ChatMsgType::MergeRecord) {
        return sendText(conv, text, target->_mentions, static_cast<int>(type), msgId);
    }

    if (type == ChatMsgType::Image) {
        if (!QFileInfo::exists(local))
            return false;
        return sendImage(conv, thumb, local, width, height, msgId);
    }

    if (local.isEmpty() || !QFileInfo::exists(local))
        return false;
    if (type == ChatMsgType::Video)
        return sendVideo(conv, local, fileName, fileSize, msgId);
    return sendFile(conv, local, fileName, fileSize, msgId);
}

QString ChatService::EnsureImageThumbnail(const QString &name, QSize *pixelSize)
{
    const QString full = ImageCachePath(name);
    const QString thumb = ImageThumbPath(name);
    if (full.isEmpty() || thumb.isEmpty() || !QFileInfo::exists(full))
        return {};

    //缩略图比原图新且能读出尺寸时直接复用，避免每次登录都重新解码大图
    if (QFileInfo::exists(thumb) &&
        QFileInfo(thumb).lastModified() >= QFileInfo(full).lastModified()) {
        const QSize cached = QImageReader(thumb).size();
        if (cached.isValid()) {
            if (pixelSize)
                *pixelSize = cached;
            return thumb;
        }
    }

    QImageReader reader(full);
    reader.setAutoTransform(true);
    QImage image = reader.read();
    if (image.isNull())
        return {};
    if (image.width() > ThumbMaxWidth || image.height() > ThumbMaxHeight)
        image = image.scaled(
            ThumbMaxWidth, ThumbMaxHeight, Qt::KeepAspectRatio, Qt::SmoothTransformation);

    //缩略图统一存 JPEG：历史消息数量多时，解码开销和磁盘占用都更小
    if (image.hasAlphaChannel()) {
        QImage canvas(image.size(), QImage::Format_RGB32);
        canvas.fill(Qt::white);
        QPainter painter(&canvas);
        painter.drawImage(0, 0, image);
        image = canvas;
    }
    QDir().mkpath(QFileInfo(thumb).absolutePath()); //先建好保存目录，之后才能创建目标文件。
    QSaveFile preview(thumb); //气泡的异步读图只会见到已经写完的缩略图。
    if (!preview.open(QIODevice::WriteOnly) || !image.save(&preview, "JPG", ThumbQuality) ||
        !preview.commit())
        return {};
    if (pixelSize)
        *pixelSize = image.size();
    return thumb;
}

//图片消息：先插入本地消息并发 4010，服务端落库后回执，再上传资源。
//返回 true 只代表消息已交给网络层
bool ChatService::sendImage(const ConversationRef &conv, const QString &thumbnail,
    const QString &uploadPath, int width, int height, const QString &retryId)
{
    auto *mgr = UserMgr::GetInstance().get();
    if (!ensureConversation(conv))
        return false;

    //上传源由输入区压缩好，这里只读一次算 md5，不再经过 QML 传递大块数据
    const QFileInfo upload_info(uploadPath);
    if (!upload_info.isFile() || upload_info.size() <= 0)
        return false;
    QFile upload(uploadPath);
    if (!upload.open(QIODevice::ReadOnly))
        return false;
    const QByteArray data = upload.readAll(); //取出当前可读的全部数据。
    upload.close();
    if (data.isEmpty())
        return false;

    const QString md5 =
        QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Md5).toHex());
    QString suffix = upload_info.suffix().toLower();
    if (suffix == "jpeg")
        suffix = QStringLiteral("jpg");
    if (suffix != "jpg" && suffix != "png")
        suffix = QStringLiteral("png");
    const QString name = resourceName(mgr->GetUid(), md5, suffix);
    const QString uniqueId = retryId.isEmpty() ? QUuid::createUuid().toString() : retryId;

    //先把压缩图复制到本机缓存：本地保留的是和服务器同一份高质量图，以后点开大图直接用；
    //缓存失败就不发消息，保留输入区让用户重试，避免本地只剩缩略图
    const QString cache = ImageCachePath(name);
    if (cache.isEmpty()) {
        qCWarning(lcApp) << "[chat] local image cache unavailable";
        return false;
    }
    //转发已缓存的图片时 uploadPath 与 cache 是同一个文件：
    //先删再复制会把源文件删掉，转发失败且原消息的图也没了
    const bool same_file =
        QFileInfo(uploadPath).absoluteFilePath() == QFileInfo(cache).absoluteFilePath();
    if (!same_file) {
        QDir().mkpath(QFileInfo(cache).absolutePath()); //先建好保存目录，之后才能创建目标文件。
        QSaveFile output(cache);
        if (!output.open(QIODevice::WriteOnly) || output.write(data) != data.size() ||
            !output.commit()) {
            qCWarning(lcApp) << "[chat] cache outgoing image failed:" << cache;
            return false;
        }
    }
    EnsureImageThumbnail(name); //气泡缩略图放在 thumbs 下，不覆盖这份压缩图

    //先让消息出现在会话里；message_id 与 thread_id 等回执补齐
    auto message = std::make_shared<TextChatData>(uniqueId, QString(), mgr->GetUid(),
        conv._peer_uid, 0, conv._thread_id, ChatMessageStatus::Sending);
    message->_msg_type = ChatMsgType::Image;
    message->_resource_name = name;
    message->_resource_md5 = md5;
    message->_resource_ready = false;
    message->_local_path = cache;
    message->_imageSource = thumbnail;
    message->_imageWidth = width;
    message->_imageHeight = height;
    message->_transferProgress = 0;
    message->_transfer_state = ResourceTransferState::Uploading;
    if (!mgr->AppendChatMsgs(conv, {message}))
        return false;

    //临时上传文件由 ChatBridge 在整批发送成功后统一删除：同一张图可能被发送两次
    _pending_images.insert(uniqueId, PendingImage{cache, name, md5, conv});

    QJsonObject frame;
    fillConversationFrame(frame, conv);
    frame["md5"] = md5;
    frame["name"] = name;
    frame["token"] = mgr->GetToken();
    frame["unique_id"] = uniqueId;
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_IMG_CHAT_MSG_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
    return true;
}

void ChatService::HandleImageRsp(const QJsonObject &data)
{
    const QString uniqueId = data.value("unique_id").toString();
    auto iter = _pending_images.find(uniqueId);
    if (iter == _pending_images.end())
        return;
    const PendingImage image = iter.value();
    _pending_images.erase(iter);

    auto *mgr = UserMgr::GetInstance().get();
    ConversationRef conv = image.conv; //失败回包可能不带会话字段，仍按发出时的目标收尾。
    const qint64 messageId = data.value("message_id").toInteger();
    const qint64 threadId = data.value("thread_id").toInteger();
    if (data.value("error").toInt(-1) != 0 || messageId <= 0 || threadId <= 0) {
        mgr->FailResourceUpload(uniqueId);
        return;
    }
    conv._thread_id = threadId;
    if (!conv.IsGroup())
        mgr->SetThreadId(conv._peer_uid, threadId);
    const auto current = mgr->FindOwnMessage(uniqueId);
    if (current && current->_message_id == messageId && current->_resource_ready)
        return; //变更同步已经确认资源可用，无需重新上传。
    mgr->UpdateChatMessage(conv, uniqueId, messageId, ChatMessageStatus::Sending);
    FileService::GetInstance()->UploadChatResource(image.name, image.path, image.md5, messageId,
        conv._peer_uid, conv._thread_id, static_cast<int>(conv._kind), uniqueId);
}

bool ChatService::sendVideo(const ConversationRef &conv, const QString &path,
    const QString &fileName, qint64, const QString &retryId)
{
    //视频和文件共用准备流程，视频另有首帧处理。
    return queueMediaPreparation(ChatMsgType::Video, conv, path, fileName, retryId);
}

bool ChatService::queueMediaPreparation(ChatMsgType type, const ConversationRef &conv,
    const QString &path, const QString &fileName, const QString &retryId)
{
    constexpr int maxPreparing = 8;
    if (!ensureConversation(conv) || _media_jobs.size() >= maxPreparing)
        return false;
    const QFileInfo source(path);
    const auto samplePath = ResourcePath(type, QStringLiteral("pending"));
    if (!source.isFile() || source.size() <= 0 || samplePath.isEmpty())
        return false;

    auto mgr = UserMgr::GetInstance();
    const int uid = mgr->GetUid();
    const QString uniqueId = retryId.isEmpty() ? QUuid::createUuid().toString() : retryId;
    const QString original = fileName.trimmed().isEmpty() ? source.fileName() : fileName.trimmed();
    const QDir directory = QFileInfo(samplePath).dir();
    const QString suffix = resourceSuffix(path);
    const auto cancelled = std::make_shared<std::atomic_bool>(false);
    if (_media_jobs.contains(uniqueId))
        return false;
    _media_jobs.insert(uniqueId, cancelled);
    auto pending = std::make_shared<TextChatData>(
        uniqueId, QString(), uid, conv._peer_uid, 0, conv._thread_id, ChatMessageStatus::Sending);
    pending->_msg_type = type;
    pending->_file_name = original;
    pending->_file_size = source.size();
    pending->_time = QDateTime::currentSecsSinceEpoch();
    pending->_local_path = path;
    pending->_transfer_state = ResourceTransferState::Preparing;
    pending->_resource_ready = false;
    if (!mgr->AppendChatMsgs(conv, {pending})) {
        _media_jobs.remove(uniqueId);
        return false;
    }

    _media_pool.start(
        [this, type, conv, path, directory, suffix, cancelled, uid, uniqueId, original] {
            QString name;
            QString md5;
            QString cache;
            qint64 size = 0;
            QFile input(path);
            QTemporaryFile staging(directory.filePath(QStringLiteral(".prepare-XXXXXX")));
            if (!cancelled->load() && input.open(QIODevice::ReadOnly) &&
                QDir().mkpath(directory.absolutePath()) && staging.open()) {
                QCryptographicHash hash(QCryptographicHash::Md5);
                bool copied = true;
                while (!input.atEnd() && !cancelled->load()) {
                    const auto bytes = input.read(64 * 1024);
                    if (bytes.isEmpty() || staging.write(bytes) != bytes.size()) {
                        copied = false;
                        break;
                    }
                    hash.addData(bytes);
                    size += bytes.size();
                }
                if (copied && !cancelled->load() && size > 0 && staging.flush()) {
                    md5 = QString::fromLatin1(hash.result().toHex());
                    name = resourceName(uid, md5, suffix);
                    const QString target = directory.filePath(name);
                    staging.close();
                    if (QFileInfo(target).size() == size) {
                        cache = target;
                    } else if (staging.rename(target)) {
                        staging.setAutoRemove(false);
                        cache = target;
                    }
                }
            }
            QMetaObject::invokeMethod(
                qApp,
                [this, type, conv, cancelled, uid, uniqueId, original, cache, name, md5, size] {
                    if (_media_jobs.value(uniqueId) != cancelled ||
                        uid != UserMgr::GetInstance()->GetUid())
                        return;
                    _media_jobs.remove(uniqueId);
                    auto mgr = UserMgr::GetInstance();
                    auto message = mgr->FindOwnMessage(uniqueId);
                    if (!message)
                        return;
                    if (cancelled->load() || cache.isEmpty() || !ensureConversation(conv)) {
                        mgr->FailResourceUpload(uniqueId);
                        return;
                    }
                    message->_resource_name = name;
                    message->_resource_md5 = md5;
                    message->_file_size = size;
                    message->_local_path = cache;
                    mgr->AppendChatMsgs(conv, {message});
                    if (type == ChatMsgType::Video) {
                        //登记到待上传任务表。
                        _pending_videos.insert(
                            uniqueId, PendingVideo{conv, cache, name, md5, original, size});
                        grabPreparedVideo(cache, uniqueId);
                    } else {
                        PendingResource resource{
                            type, conv, cache, name, md5, original, size, {}, uniqueId};
                        _pending_resources.insert(uniqueId, resource); //登记到待上传任务表。
                        sendResourceRequest(resource);
                    }
                },
                Qt::QueuedConnection);
        });
    return true;
}

void ChatService::grabPreparedVideo(const QString &cache, const QString &uniqueId)
{
    //首帧异步提取：拿到后再上传缩略图，缩略图完成后才发 4013
    auto *thumbnailer = new VideoThumbnailer(FileService::GetInstance().get());
    QObject::connect(thumbnailer, &VideoThumbnailer::finished, qApp,
        [this, thumbnailer, uniqueId](const QImage &image) {
            thumbnailer->deleteLater(); //交由所属事件循环销毁对象。
            startVideoMessage(uniqueId, image);
        });
    QObject::connect(thumbnailer, &VideoThumbnailer::failed, qApp, [this, thumbnailer, uniqueId] {
        thumbnailer->deleteLater(); //交由所属事件循环销毁对象。
        startVideoMessage(uniqueId, QImage());
    });
    thumbnailer->grab(cache);
}

//首帧提取完成后：保存并上传缩略图，等它结束再发消息；失败就直接发无预览的视频
void ChatService::startVideoMessage(const QString &uniqueId, const QImage &image)
{
    auto pending = _pending_videos.constFind(uniqueId);
    if (pending == _pending_videos.constEnd())
        return; //账号已切换或发送已取消

    QString thumbName;
    if (!image.isNull()) {
        const QByteArray bytes = encodeVideoThumb(image);
        if (!bytes.isEmpty()) {
            const QString md5 = QString::fromLatin1(
                QCryptographicHash::hash(bytes, QCryptographicHash::Md5).toHex());
            //取出本次处理用的缩略图资源名。
            thumbName = resourceName(UserMgr::GetInstance()->GetUid(), md5, QStringLiteral("jpg"));
            const QString thumbPath = VideoThumbPath(thumbName);
            if (!thumbPath.isEmpty()) {
                QDir().mkpath(QFileInfo(thumbPath).absolutePath()); //先建好保存目录，之后才能创建目标文件。
                QSaveFile file(thumbPath);
                if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() &&
                    file.commit()) {
                    UserMgr::GetInstance()->SetLocalVideoThumb(
                        pending->conv, uniqueId, thumbPath, image.size());
                    auto message = UserMgr::GetInstance()->FindOwnMessage(uniqueId);
                    if (message)
                        message->_thumb_name = thumbName;

                    _uploading_video_thumbs.insert(uniqueId);
                    FileService::GetInstance()->UploadChatResource(
                        thumbName, thumbPath, md5, 0, 0, 0, 1, uniqueId);
                    return; //上传完成后由 chatResourceFinished 继续
                }
            }
        }
    }

    sendVideoRequest(uniqueId, {}); //没有可用首帧也照常发视频。
}

void ChatService::sendVideoRequest(const QString &uniqueId, const QString &thumbName)
{
    auto pending = _pending_videos.find(uniqueId);
    if (pending == _pending_videos.end())
        return;
    const PendingVideo video = pending.value();
    _pending_videos.erase(pending); //移除待上传任务表。
    if (!ensureConversation(video.conv)) {
        UserMgr::GetInstance()->FailResourceUpload(uniqueId);
        return;
    }

    auto message = UserMgr::GetInstance()->FindOwnMessage(uniqueId);
    if (message)
        message->_thumb_name = thumbName;

    PendingResource resource;
    resource.type = ChatMsgType::Video;
    resource.conv = video.conv;
    resource.path = video.path;
    resource.name = video.name;
    resource.md5 = video.md5;
    resource.file_name = video.file_name;
    resource.file_size = video.file_size;
    resource.thumb_name = thumbName;
    resource.unique_id = uniqueId;
    _pending_resources.insert(uniqueId, resource); //登记到待上传任务表。
    sendResourceRequest(resource);
}

bool ChatService::sendFile(const ConversationRef &conv, const QString &path,
    const QString &fileName, qint64, const QString &retryId)
{
    //文件先准备本地上传材料，再由统一的附件链路发送。
    return queueMediaPreparation(ChatMsgType::File, conv, path, fileName, retryId);
}

//请求中只带资源描述；数据分片交给文件服务，避免长连接占用较大包体。
void ChatService::sendResourceRequest(const PendingResource &resource)
{
    auto *mgr = UserMgr::GetInstance().get();
    QJsonObject frame;
    fillConversationFrame(frame, resource.conv);
    frame["msg_type"] = static_cast<int>(resource.type);
    frame["name"] = resource.name;
    frame["file_name"] = resource.file_name;
    frame["file_size"] = static_cast<double>(resource.file_size);
    frame["thumb"] = resource.thumb_name;
    frame["md5"] = resource.md5;
    frame["token"] = mgr->GetToken();
    frame["unique_id"] = resource.unique_id;
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_RESOURCE_CHAT_MSG_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}

//4014 回执：补齐服务端消息 ID 后把资源本体交给 FileService 上传。
//会话上下文直接取自在途记录，回包里的 touid 在群聊里没有意义
void ChatService::HandleResourceRsp(const QJsonObject &data)
{
    const QString uniqueId = data.value("unique_id").toString();
    auto pending = _pending_resources.find(uniqueId);
    if (pending == _pending_resources.end())
        return;
    const PendingResource resource = pending.value();
    _pending_resources.erase(pending); //移除待上传任务表。

    auto *mgr = UserMgr::GetInstance().get();
    const qint64 messageId = data.value("message_id").toInteger();
    if (data.value("error").toInt(1) != 0 || messageId <= 0) {
        mgr->FailResourceUpload(uniqueId);
        return;
    }

    ConversationRef conv = resource.conv;
    const qint64 threadId = data.value("thread_id").toVariant().toLongLong();
    if (threadId > 0) {
        conv._thread_id = threadId;
        if (conv._kind == ThreadType::Private && conv._peer_uid > 0)
            mgr->SetThreadId(conv._peer_uid, threadId); //补上已确认的会话编号。
    }
    const auto current = mgr->FindOwnMessage(uniqueId);
    if (current && current->_message_id == messageId && current->_resource_ready)
        return;
    mgr->UpdateChatMessage(conv, uniqueId, messageId, ChatMessageStatus::Sending);
    mgr->SetUploadState(conv, uniqueId, ResourceTransferState::Uploading, 0);
    FileService::GetInstance()->UploadChatResource(resource.name, resource.path, resource.md5,
        messageId, conv._peer_uid, conv._thread_id, static_cast<int>(conv._kind), uniqueId);
}
