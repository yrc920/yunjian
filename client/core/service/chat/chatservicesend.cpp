#include "chatservice.h"
#include "usermgr.h"
#include "log.h"
#include "fileservice.h"
#include "sessionservice.h"
#include "tcpmgr.h"
#include "videothumbnail.h"
#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QTimer>
#include <QUrl>
#include <QUuid>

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
    QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix.isEmpty() || suffix.size() > MaxSuffixLength)
        return QStringLiteral("bin");
    for (const QChar ch : suffix) {
        if (!ch.isLetterOrNumber())
            return QStringLiteral("bin");
    }
    return suffix;
}

//视频/文件按上传者的原文件名保存：去掉路径分隔符与系统保留字符，
//并把 UTF-8 长度压到 80 字节以内，给重名后缀和扩展名留空间
QString safeBaseName(const QString &original)
{
    QString base = QFileInfo(original).completeBaseName().trimmed();
    if (base.isEmpty())
        base = QStringLiteral("文件");

    QString cleaned;
    cleaned.reserve(base.size());
    for (const QChar ch : base) {
        if (ch.unicode() < 0x20 || QStringLiteral("/\\:*?\"<>|").contains(ch))
            cleaned += QLatin1Char('_');
        else
            cleaned += ch;
    }
    while (cleaned.startsWith(QLatin1Char('.')))
        cleaned.remove(0, 1);
    while (!cleaned.isEmpty() && cleaned.toUtf8().size() > 80)
        cleaned.chop(1);
    return cleaned.isEmpty() ? QStringLiteral("文件") : cleaned;
}

QString fileMd5(const QString &path);

//重名时追加 (2)、(3)：内容 md5 相同的同名文件视为同一份，重复发送不再堆副本
QString uniqueResourceName(ChatMsgType type, const QString &sourcePath,
                           const QString &original, qint64 sourceSize,
                           const QString &contentMd5)
{
    const QString base = safeBaseName(original);
    const QString suffix = resourceSuffix(sourcePath);
    for (int index = 1; index < 1000; ++index) {
        const QString name = index == 1
            ? base + QLatin1Char('.') + suffix
            : QStringLiteral("%1 (%2).%3").arg(base).arg(index).arg(suffix);
        const QString target = ChatService::ResourcePath(type, name);
        if (target.isEmpty() || !QFileInfo::exists(target))
            return name;
        if (QFileInfo(target).size() == sourceSize && fileMd5(target) == contentMd5)
            return name; //同一份内容沿用已有资源名
    }
    return base + QLatin1Char('.') + suffix;
}

//大视频不能整体读进内存，按流计算 md5
QString fileMd5(const QString &path)
{
    QFile file(path);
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
    QImage image = source;
    if (image.width() > VideoThumbMaxWidth || image.height() > VideoThumbMaxHeight)
        image = image.scaled(VideoThumbMaxWidth, VideoThumbMaxHeight, Qt::KeepAspectRatio,
            Qt::SmoothTransformation);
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
    if (conv._kind == ChatThreadKind::Group) {
        if (conv._thread_id <= 0)
            return false;
        //已离开的群只能看历史：服务端已经把我移出成员表，发出去也会被拒
        auto group = mgr->GetGroup(conv._thread_id);
        return group && group->_left_state == 0;
    }
    if (!mgr->GetFriendById(conv._peer_uid))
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

// 打开会话：只有登录就绪、会话不存在且没有在途请求时才发 4001，
// 避免连续点同一个好友时重复建 thread
void ChatService::ensurePrivateChat(int uid)
{
    auto *mgr = UserMgr::GetInstance().get();
    if (!SessionService::GetInstance()->isReady() || uid <= 0 || mgr->ThreadId(uid) > 0
        || mgr->HasPendingPrivateChat(uid))
        return;
    mgr->MarkPrivateChatPending(uid, true);
    QJsonObject request{{"fromuid", mgr->GetUid()}, {"touid", uid}};
    emit TcpMgr::GetInstance()->sig_send_data(ReqId::ID_CREATE_PRIVATE_CHAT_REQ,
        QJsonDocument(request).toJson(QJsonDocument::Compact));
}

// 发送文本：先落一条本地待确认消息，再按服务端帧上限拆分发送。
// 返回 true 只代表已交给网络层，不代表对方收到
bool ChatService::sendText(const ConversationRef &conv, const QString &text,
                           const QStringList &mentions, int type)
{
    auto *mgr = UserMgr::GetInstance().get();
    if (!ensureConversation(conv))
        return false;
    if (text.isEmpty())
        return true;

    const int from = mgr->GetUid();
    qsizetype offset = 0;
    while (offset < text.size()) {
        const QString msgId = QUuid::createUuid().toString();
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
        QByteArray payload;
        QString content;

        // 服务端单帧请求上限 8KB。按 JSON 编码后的字节数分帧，
        // 留出 1KB 余量给转发字段与格式化；UTF-16 代理对不可拆开。
        // content 为空时强制接收第一个字符，否则单字符加头部就超限会让 offset 不前进
        while (offset < text.size()) {
            const qsizetype count = text.at(offset).isHighSurrogate()
                && offset + 1 < text.size() && text.at(offset + 1).isLowSurrogate() ? 2 : 1;
            const QString next = content + text.mid(offset, count);
            QJsonObject item{{"msgid", msgId}, {"content", next}};
            //合并转发不拆帧：整包在发送前已经校验过 6KB
            if (type != 0)
                item["type"] = type;
            frame["text_array"] = QJsonArray{item};
            const QByteArray encoded = QJsonDocument(frame).toJson(QJsonDocument::Compact);
            if (encoded.size() > 7000 && !content.isEmpty())
                break;
            content = next;
            payload = encoded;
            offset += count;
        }

        emit TcpMgr::GetInstance()->sig_send_data(ReqId::ID_TEXT_CHAT_MSG_REQ, payload);
        auto pending = std::make_shared<TextChatData>(msgId, content, from, conv._peer_uid, 0,
            conv._thread_id, ChatMessageStatus::Sending);
        if (type == static_cast<int>(ChatMsgType::MergeRecord))
            pending->_msg_type = ChatMsgType::MergeRecord;
        //先按本机时间占位，回执带回服务端时间后原地覆盖，避免发送中这一行没有时间
        pending->_time = QDateTime::currentSecsSinceEpoch();
        mgr->AppendChatMsgs(conv, {pending});
        StartSendTimeout(conv, msgId);
    }
    return true;
}

//发出后等回执的兜底：网络半死（连着但不通）时心跳不一定立刻断，
//用 10 秒超时把消息标失败，比让用户盯着"发送中"更好
void ChatService::StartSendTimeout(const ConversationRef &conv, const QString &msgId)
{
    QTimer::singleShot(10000, [conv, msgId] {
        UserMgr::GetInstance()->MarkMessageFailed(conv, msgId);
    });
}

//重发失败消息：先取出内容与本地文件，删掉旧记录，再走一遍正常的发送流程。
//文本直接复用；图片用缩略图重传；视频/文件必须有本机原文件，否则只能重新选择
bool ChatService::RetryMessage(const ConversationRef &conv, const QString &msgId)
{
    auto *mgr = UserMgr::GetInstance().get();
    //按客户端 msgid 全局查找：会话还没拿到 thread_id 时也能定位到这条占位消息
    auto target = mgr->FindMessageByUniqueId(msgId);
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

    if (type == ChatMsgType::Text) {
        mgr->RemoveChatMessage(conv, msgId);
        return sendText(conv, text);
    }

    if (type == ChatMsgType::Image) {
        QString path = thumb;
        if (path.startsWith(QStringLiteral("file://")))
            path = QUrl(path).toLocalFile();
        if (path.startsWith(QStringLiteral("data:")) || !QFileInfo::exists(path)) {
            return false; //调用方据此提示"原文件已不在本机"
        }
        mgr->RemoveChatMessage(conv, msgId);
        return sendImage(conv, thumb, path, width, height);
    }

    if (local.isEmpty() || !QFileInfo::exists(local))
        return false;
    mgr->RemoveChatMessage(conv, msgId);
    if (type == ChatMsgType::Video)
        return sendVideo(conv, local, fileName, fileSize);
    return sendFile(conv, local, fileName, fileSize);
}

QString ChatService::EnsureImageThumbnail(const QString &name, QSize *pixelSize)
{
    const QString full = ImageCachePath(name);
    const QString thumb = ImageThumbPath(name);
    if (full.isEmpty() || thumb.isEmpty() || !QFileInfo::exists(full))
        return {};

    //缩略图比原图新且能读出尺寸时直接复用，避免每次登录都重新解码大图
    if (QFileInfo::exists(thumb)
        && QFileInfo(thumb).lastModified() >= QFileInfo(full).lastModified()) {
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
        image = image.scaled(ThumbMaxWidth, ThumbMaxHeight, Qt::KeepAspectRatio,
            Qt::SmoothTransformation);

    //缩略图统一存 JPEG：历史消息数量多时，解码开销和磁盘占用都更小
    if (image.hasAlphaChannel()) {
        QImage canvas(image.size(), QImage::Format_RGB32);
        canvas.fill(Qt::white);
        QPainter painter(&canvas);
        painter.drawImage(0, 0, image);
        image = canvas;
    }
    QDir().mkpath(QFileInfo(thumb).absolutePath());
    if (!image.save(thumb, "JPG", ThumbQuality))
        return {};
    if (pixelSize)
        *pixelSize = image.size();
    return thumb;
}

// 图片消息：先插入本地消息并发 4010，服务端落库后回执，再上传资源。
// 返回 true 只代表消息已交给网络层
bool ChatService::sendImage(const ConversationRef &conv, const QString &thumbnail,
    const QString &uploadPath, int width, int height)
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
    const QByteArray data = upload.readAll();
    upload.close();
    if (data.isEmpty())
        return false;

    const QString md5 = QString::fromLatin1(
        QCryptographicHash::hash(data, QCryptographicHash::Md5).toHex());
    QString suffix = upload_info.suffix().toLower();
    if (suffix == "jpeg")
        suffix = QStringLiteral("jpg");
    if (suffix != "jpg" && suffix != "png")
        suffix = QStringLiteral("png");
    const QString name = md5 + QLatin1Char('.') + suffix; //内容相同即同名，服务器只存一份
    const QString uniqueId = QUuid::createUuid().toString();

    //先把压缩图复制到本机缓存：本地保留的是和服务器同一份高质量图，以后点开大图直接用；
    //缓存失败就不发消息，保留输入区让用户重试，避免本地只剩缩略图
    const QString cache = ImageCachePath(name);
    if (cache.isEmpty()) {
        qCWarning(lcApp) << "[chat] local image cache unavailable";
        return false;
    }
    //转发已缓存的图片时 uploadPath 与 cache 是同一个文件：
    //先删再复制会把源文件删掉，转发失败且原消息的图也没了
    const bool same_file = QFileInfo(uploadPath).absoluteFilePath()
        == QFileInfo(cache).absoluteFilePath();
    if (!same_file) {
        QDir().mkpath(QFileInfo(cache).absolutePath());
        QFile::remove(cache);
        if (!QFile::copy(uploadPath, cache)) {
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
    message->_local_path = cache;
    message->_imageSource = thumbnail;
    message->_imageWidth = width;
    message->_imageHeight = height;
    message->_transferProgress = 0;
    message->_transfer_state = ResourceTransferState::Uploading;
    mgr->AppendChatMsgs(conv, {message});

    //临时上传文件由 ChatBridge 在整批发送成功后统一删除：同一张图可能被发送两次
    _pending_images.insert(uniqueId, PendingImage{cache, name, md5, conv});

    QJsonObject frame;
    fillConversationFrame(frame, conv);
    frame["md5"] = md5;
    frame["name"] = name;
    frame["token"] = mgr->GetToken();
    frame["unique_id"] = uniqueId;
    emit TcpMgr::GetInstance()->sig_send_data(ReqId::ID_IMG_CHAT_MSG_REQ,
        QJsonDocument(frame).toJson(QJsonDocument::Compact));
    return true;
}

void ChatService::uploadPendingImage(const QString &uniqueId, qint64 messageId,
                                     const ConversationRef &conv)
{
    auto iter = _pending_images.find(uniqueId);
    if (iter == _pending_images.end())
        return;
    const PendingImage image = iter.value();
    _pending_images.erase(iter);

    FileService::GetInstance()->UploadChatResource(image.name, image.path, image.md5,
        messageId, conv._peer_uid, conv._thread_id, static_cast<int>(conv._kind), uniqueId);
}

void ChatService::discardPendingImage(const QString &uniqueId)
{
    _pending_images.remove(uniqueId); //服务端没落库，图片不需要上传
}

bool ChatService::sendVideo(const ConversationRef &conv, const QString &path,
                            const QString &fileName, qint64 fileSize)
{
    Q_UNUSED(fileSize);
    auto *mgr = UserMgr::GetInstance().get();
    if (!ensureConversation(conv))
        return false;

    const QFileInfo source(path);
    if (!source.isFile() || source.size() <= 0) {
        qCWarning(lcApp) << "[chat] video source unavailable:" << path;
        return false;
    }
    const QString md5 = fileMd5(path);
    if (md5.isEmpty()) {
        qCWarning(lcApp) << "[chat] video md5 failed:" << path;
        return false;
    }
    const QString original = fileName.trimmed().isEmpty() ? source.fileName() : fileName.trimmed();
    //视频按原文件名落盘，重名才追加序号；图片仍按内容 md5 命名
    const QString name = uniqueResourceName(ChatMsgType::Video, path, original, source.size(), md5);
    const QString cache = ResourcePath(ChatMsgType::Video, name);
    if (cache.isEmpty()) {
        qCWarning(lcApp) << "[chat] video cache path unavailable";
        return false;
    }

    if (!QDir().mkpath(QFileInfo(cache).absolutePath())) {
        qCWarning(lcApp) << "[chat] create video dir failed:" << cache;
        return false;
    }
    if (!QFileInfo::exists(cache) || QFileInfo(cache).size() != source.size()) {
        QFile::remove(cache);
        if (!QFile::copy(path, cache)) {
            qCWarning(lcApp) << "[chat] cache video failed:" << path << cache;
            return false;
        }
    }
    const qint64 size = QFileInfo(cache).size();
    const QString uniqueId = QUuid::createUuid().toString();

    auto message = std::make_shared<TextChatData>(uniqueId, QString(), mgr->GetUid(),
        conv._peer_uid, 0, conv._thread_id, ChatMessageStatus::Sending);
    message->_msg_type = ChatMsgType::Video;
    message->_resource_name = name;
    message->_resource_md5 = md5;
    message->_file_name = original;
    message->_file_size = size;
    message->_local_path = cache;
    message->_transfer_state = ResourceTransferState::Preparing;
    mgr->AppendChatMsgs(conv, {message});

    _pending_videos.insert(uniqueId, PendingVideo{conv, cache, name, md5,
        message->_file_name, size});

    //首帧异步提取：拿到后再上传缩略图，缩略图完成后才发 4013
    auto *thumbnailer = new VideoThumbnailer(FileService::GetInstance().get());
    QObject::connect(thumbnailer, &VideoThumbnailer::finished, qApp,
                     [this, thumbnailer, uniqueId](const QImage &image) {
        thumbnailer->deleteLater();
        startVideoMessage(uniqueId, image);
    });
    QObject::connect(thumbnailer, &VideoThumbnailer::failed, qApp,
                     [this, thumbnailer, uniqueId] {
        thumbnailer->deleteLater();
        startVideoMessage(uniqueId, QImage());
    });
    thumbnailer->grab(cache);
    return true;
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
            thumbName = md5 + QStringLiteral(".jpg");
            const QString thumbPath = VideoThumbPath(thumbName);
            if (!thumbPath.isEmpty()) {
                QDir().mkpath(QFileInfo(thumbPath).absolutePath());
                QFile file(thumbPath);
                if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size()) {
                    file.close();
                    UserMgr::GetInstance()->SetLocalVideoThumb(pending->conv, uniqueId,
                        thumbPath, image.size());
                    auto message = UserMgr::GetInstance()->FindMessageByUniqueId(uniqueId);
                    if (message)
                        message->_thumb_name = thumbName;

                    _video_by_thumb.insert(thumbName, uniqueId);
                    FileService::GetInstance()->UploadChatResource(thumbName, thumbPath, md5,
                        0, 0, 0, 1, QString());
                    return; //上传完成后由 chatResourceFinished 继续
                }
                file.close();
                QFile::remove(thumbPath);
            }
        }
    }

    sendVideoRequest(uniqueId, thumbName); //没有可用首帧也照常发视频
}

void ChatService::sendVideoRequest(const QString &uniqueId, const QString &thumbName)
{
    auto pending = _pending_videos.find(uniqueId);
    if (pending == _pending_videos.end())
        return;
    const PendingVideo video = pending.value();
    _pending_videos.erase(pending);

    auto message = UserMgr::GetInstance()->FindMessageByUniqueId(uniqueId);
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
    _pending_resources.insert(uniqueId, resource);
    sendResourceRequest(resource);
}

bool ChatService::sendFile(const ConversationRef &conv, const QString &path,
                           const QString &fileName, qint64 fileSize)
{
    Q_UNUSED(fileSize);
    auto *mgr = UserMgr::GetInstance().get();
    if (!ensureConversation(conv))
        return false;

    const QFileInfo source(path);
    if (!source.isFile() || source.size() <= 0) {
        qCWarning(lcApp) << "[chat] file source unavailable:" << path;
        return false;
    }
    const QString md5 = fileMd5(path);
    if (md5.isEmpty()) {
        qCWarning(lcApp) << "[chat] file md5 failed:" << path;
        return false;
    }
    const QString original = fileName.trimmed().isEmpty() ? source.fileName() : fileName.trimmed();
    //文件同样按原文件名保存，下载后可以直接用这个名字打开或另存
    const QString name = uniqueResourceName(ChatMsgType::File, path, original, source.size(), md5);
    const QString cache = ResourcePath(ChatMsgType::File, name);
    if (cache.isEmpty()) {
        qCWarning(lcApp) << "[chat] file cache path unavailable";
        return false;
    }

    if (!QDir().mkpath(QFileInfo(cache).absolutePath())) {
        qCWarning(lcApp) << "[chat] create file dir failed:" << cache;
        return false;
    }
    if (!QFileInfo::exists(cache) || QFileInfo(cache).size() != source.size()) {
        QFile::remove(cache);
        if (!QFile::copy(path, cache)) {
            qCWarning(lcApp) << "[chat] cache file failed:" << path << cache;
            return false;
        }
    }
    const qint64 size = QFileInfo(cache).size();
    const QString uniqueId = QUuid::createUuid().toString();

    auto message = std::make_shared<TextChatData>(uniqueId, QString(), mgr->GetUid(),
        conv._peer_uid, 0, conv._thread_id, ChatMessageStatus::Sending);
    message->_msg_type = ChatMsgType::File;
    message->_resource_name = name;
    message->_resource_md5 = md5;
    message->_file_name = original;
    message->_file_size = size;
    message->_local_path = cache;
    message->_transfer_state = ResourceTransferState::Preparing;
    mgr->AppendChatMsgs(conv, {message});

    PendingResource resource;
    resource.type = ChatMsgType::File;
    resource.conv = conv;
    resource.path = cache;
    resource.name = name;
    resource.md5 = md5;
    resource.file_name = message->_file_name;
    resource.file_size = size;
    resource.unique_id = uniqueId;
    _pending_resources.insert(uniqueId, resource);
    sendResourceRequest(resource);
    return true;
}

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
    emit TcpMgr::GetInstance()->sig_send_data(ReqId::ID_RESOURCE_CHAT_MSG_REQ,
        QJsonDocument(frame).toJson(QJsonDocument::Compact));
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
    _pending_resources.erase(pending);

    auto *mgr = UserMgr::GetInstance().get();
    if (data.value("error").toInt(1) != 0) {
        mgr->UpdateChatMessage(resource.conv, uniqueId, 0, ChatMessageStatus::Failed);
        mgr->SetResourceStateByUniqueId(resource.conv, uniqueId,
            ResourceTransferState::Failed, -1);
        return;
    }

    ConversationRef conv = resource.conv;
    const qint64 threadId = data.value("thread_id").toVariant().toLongLong();
    if (threadId > 0) {
        conv._thread_id = threadId;
        if (conv._kind == ChatThreadKind::Private && conv._peer_uid > 0)
            mgr->SetThreadId(conv._peer_uid, threadId);
    }
    const qint64 messageId = data.value("message_id").toVariant().toLongLong();
    mgr->UpdateChatMessage(conv, uniqueId, messageId, ChatMessageStatus::Sending);
    mgr->SetResourceStateByUniqueId(conv, uniqueId, ResourceTransferState::Uploading, 0);
    FileService::GetInstance()->UploadChatResource(resource.name, resource.path,
        resource.md5, messageId, conv._peer_uid, conv._thread_id,
        static_cast<int>(conv._kind), uniqueId);
}
