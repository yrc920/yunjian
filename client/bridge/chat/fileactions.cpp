#include "chatbridge.h"

#include "core/service/chatservice.h"
#include "core/state/chatdata.h"
#include "core/state/usermgr.h"
#include "protocol/Protocol.h"

#include <QByteArray>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QIODevice>
#include <QMimeData>
#include <QProcess>
#include <QSaveFile>
#include <QString>
#include <QUrl>
#include <QVariant>

//资源按钮可能打开现有文件，也可能先发起下载。复制与另存为都使用真实的本机文件。

void ChatBridge::clearMediaCache()
{
    ChatService::GetInstance()->ClearMediaCache();
    _chatNotice = tr("本地图片、视频与文件已清除");
    emit chatNoticeChanged();
}

void ChatBridge::downloadResource(qint64 messageId)
{
    //先按消息编号定位资源，实际下载由消息服务排队。
    ChatService::GetInstance()->DownloadResource(messageId);
}

void ChatBridge::toggleResourceTransfer(qint64 messageId, const QString &msgId)
{
    //等待传输的文件按消息号或尚未确认的本地编号切换状态。
    ChatService::GetInstance()->ToggleResourceTransfer(messageId, msgId);
}

QString ChatBridge::resourceUrl(qint64 messageId)
{
    QString path = savedPath(messageId);
    if (path.isEmpty())
        path = ChatService::LocalPathForMessage(messageId);
    //转换为界面可以直接打开的本机 URL。
    return path.isEmpty() ? QString() : QUrl::fromLocalFile(path).toString();
}

bool ChatBridge::openResource(qint64 messageId)
{
    const bool hadSaved = _saved_paths.contains(messageId);
    const QString saved = savedPath(messageId);
    if (hadSaved && saved.isEmpty())
        emit resourceNotice(tr("另存的文件已被移动或删除，已打开本地缓存"));
    const QString local = saved.isEmpty() ? ChatService::LocalPathForMessage(messageId) : saved;
    if (local.isEmpty()) {
        UserMgr::GetInstance()->MarkResourceMissing(messageId);
        emit resourceNotice(tr("本地文件已被移动或删除，请重新下载"));
        return false;
    }
    return QDesktopServices::openUrl(QUrl::fromLocalFile(local)); //文件用系统默认程序打开
}

//另存为：本机已有资源就直接复制；还没下载时排队，下载完成后由 processPendingSaves 收尾
int ChatBridge::saveResourceAs(qint64 messageId, const QUrl &target)
{
    if (!target.isLocalFile())
        return 0;
    const QString destination = target.toLocalFile();
    if (destination.isEmpty())
        return 0;

    const QString source = ChatService::LocalPathForMessage(messageId);
    if (!source.isEmpty()) {
        if (!copyToPath(source, destination))
            return 0;
        _saved_paths.insert(messageId, destination);
        return 1;
    }

    auto message = UserMgr::GetInstance()->FindMessage(messageId);
    if (!message || message->_resource_name.isEmpty())
        return 0;
    if (message->_transfer_state == ResourceTransferState::Done)
        UserMgr::GetInstance()->MarkResourceMissing(messageId); //本地已丢失，重新下载
    _pending_saves.insert(messageId, destination); //登记到等待下载完成的另存任务。
    if (message->_transfer_state == ResourceTransferState::DownloadPaused)
        ChatService::GetInstance()->ToggleResourceTransfer(messageId, message->_msg_id);
    else
        ChatService::GetInstance()->DownloadResource(messageId);
    return 2;
}

//下载结束后检查排队中的另存为；成功/失败都通过信号回到界面，不静默丢失
void ChatBridge::processPendingSaves()
{
    if (_pending_saves.isEmpty())
        return;
    auto *mgr = UserMgr::GetInstance().get();
    for (auto it = _pending_saves.begin(); it != _pending_saves.end();) {
        const qint64 messageId = it.key();
        const QString destination = it.value();
        auto message = mgr->FindMessage(messageId);
        if (!message) {
            it = _pending_saves.erase(it);
            emit resourceSaved(false, destination);
            continue;
        }
        if (message->_transfer_state == ResourceTransferState::Failed) {
            it = _pending_saves.erase(it);
            emit resourceSaved(false, destination);
            continue;
        }
        if (message->_transfer_state != ResourceTransferState::Done) {
            ++it;
            continue;
        }
        const QString source = ChatService::LocalPathForMessage(messageId);
        const bool ok = !source.isEmpty() && copyToPath(source, destination);
        if (ok)
            _saved_paths.insert(messageId, destination);
        it = _pending_saves.erase(it);
        emit resourceSaved(ok, destination);
    }
}

//QSaveFile 先写临时文件再原子替换，复制中途失败不会破坏目标位置的原文件
bool ChatBridge::copyToPath(const QString &source, const QString &destination)
{
    const QFileInfo sourceInfo(source);
    const QFileInfo targetInfo(destination);
    if (sourceInfo.absoluteFilePath() == targetInfo.absoluteFilePath())
        return true;

    QFile input(source);
    if (!input.open(QIODevice::ReadOnly))
        return false;
    QDir().mkpath(targetInfo.absolutePath()); //先建好保存目录，之后才能创建目标文件。
    QSaveFile output(destination);
    if (!output.open(QIODevice::WriteOnly))
        return false;
    while (!input.atEnd()) {
        const QByteArray chunk = input.read(1 << 20);
        if (output.write(chunk) != chunk.size()) {
            output.cancelWriting();
            return false;
        }
    }
    return output.commit();
}

//已另存的位置优先；文件被移动/删除时清掉记录并返回空
QString ChatBridge::savedPath(qint64 messageId)
{
    const QString path = _saved_paths.value(messageId);
    if (path.isEmpty())
        return {};
    if (QFileInfo::exists(path))
        return path;
    _saved_paths.remove(messageId);
    return {};
}

//在系统文件管理器中定位资源：Windows 选中文件，macOS 用 Finder 显示，Linux 打开所在目录
bool ChatBridge::revealResource(qint64 messageId)
{
    const bool hasSaved = _saved_paths.contains(messageId);
    const QString saved = savedPath(messageId);
    if (hasSaved && saved.isEmpty()) {
        emit resourceNotice(tr("另存的文件已被移动或删除"));
        return false; //用户明确另存过，就不能悄悄跳回下载缓存
    }
    const QString path = saved.isEmpty() ? ChatService::LocalPathForMessage(messageId) : saved;
    if (path.isEmpty()) {
        UserMgr::GetInstance()->MarkResourceMissing(messageId);
        emit resourceNotice(tr("本地文件已被移动或删除，请重新下载"));
        return false;
    }
#if defined(Q_OS_WIN)
    //在应用之外启动系统程序。
    return QProcess::startDetached(QStringLiteral("explorer.exe"),
        {QStringLiteral("/select,"), QDir::toNativeSeparators(path)});
#elif defined(Q_OS_MACOS)
    //在应用之外启动系统程序。
    return QProcess::startDetached(QStringLiteral("open"), {QStringLiteral("-R"), path});
#else
    //将地址交给系统处理。
    return QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
}

void ChatBridge::markResourceMissing(qint64 messageId)
{
    //本机文件被移走时重置资源卡片，让用户重新下载。
    UserMgr::GetInstance()->MarkResourceMissing(messageId);
}

bool ChatBridge::copyText(const QString &text)
{
    if (text.isEmpty())
        return false;
    QGuiApplication::clipboard()->setText(text); //更新组件或剪贴板中的文本。
    return true;
}

//图片复制优先用压缩图，缺失时用气泡缩略图；data URL 也能直接解码
bool ChatBridge::copyImage(qint64 messageId, const QUrl &fallback)
{
    QImage image;
    QString path = savedPath(messageId);
    if (path.isEmpty())
        path = ChatService::LocalPathForMessage(messageId);
    if (!path.isEmpty())
        image = QImage(path);
    if (image.isNull() && !fallback.isEmpty()) {
        if (fallback.isLocalFile()) {
            image = QImage(fallback.toLocalFile());
        } else if (fallback.scheme() == QStringLiteral("data")) {
            const QByteArray encoded = QByteArray::fromPercentEncoding(
                fallback.toString().section(QLatin1Char(','), 1).toLatin1());
            image = QImage::fromData(encoded);
        }
    }
    if (image.isNull())
        return false;
    QGuiApplication::clipboard()->setImage(image);
    return true;
}

//视频/文件复制：剪贴板里放文件 URL，不复制字节，避免大文件卡住界面
bool ChatBridge::copyResourceFile(qint64 messageId)
{
    QString path = savedPath(messageId);
    if (path.isEmpty())
        path = ChatService::LocalPathForMessage(messageId);
    if (path.isEmpty())
        return false;
    auto *mime = new QMimeData;
    mime->setUrls({QUrl::fromLocalFile(path)});
    QGuiApplication::clipboard()->setMimeData(mime);
    return true;
}

QVariantList ChatBridge::mediaItems()
{
    QVariantList items;
    auto thread = UserMgr::GetInstance()->ThreadData(_currentThreadId);
    if (!thread)
        return items;

    for (const auto &message : thread->_chat_msgs) {
        if (!message)
            continue;
        if (message->_msg_type == ChatMsgType::Image) {
            QString url = savedPath(message->_message_id);
            if (url.isEmpty())
                url = ChatService::LocalPathForMessage(message->_message_id);
            if (!url.isEmpty())
                url = QUrl::fromLocalFile(url).toString();
            else if (!message->_imageSource.isEmpty())
                url = message->_imageSource; //退到缩略图或 data URL
            if (url.isEmpty())
                continue;
            //追加到当前批次的条目。
            items.append(QVariantMap{{QStringLiteral("messageId"), message->_message_id},
                {QStringLiteral("type"), 1}, {QStringLiteral("url"), url},
                {QStringLiteral("title"), tr("图片")}});
        } else if (message->_msg_type == ChatMsgType::Video &&
                   message->_transfer_state == ResourceTransferState::Done) {
            QString path = savedPath(message->_message_id);
            if (path.isEmpty())
                path = ChatService::LocalPathForMessage(message->_message_id);
            if (path.isEmpty())
                continue;
            //追加到当前批次的条目。
            items.append(QVariantMap{{QStringLiteral("messageId"), message->_message_id},
                {QStringLiteral("type"), 2},
                {QStringLiteral("url"), QUrl::fromLocalFile(path).toString()},
                {QStringLiteral("title"),
                    message->_file_name.isEmpty() ? tr("视频") : message->_file_name}});
        }
    }
    return items;
}
