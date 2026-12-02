#include "chatservice.h"

#include "core/service/fileservice.h"
#include "core/service/sessionservice.h"
#include "core/state/usermgr.h"
#include "network/filetcpmgr.h"
#include "network/types.h"
#include "network/tcpmgr.h"
#include "protocol/Protocol.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QSize>
#include <QString>
#include <QTimer>

//把读游标、附件回包和实际显示进度接到消息状态。离开会话或切账号时收束在途任务。

ChatService::~ChatService() = default;

ChatService::ChatService()
{
    _media_pool.setMaxThreadCount(1);
    //资源上传的进度和结果由 FileService 汇总，这里按资源名更新对应消息
    auto *file = FileService::GetInstance().get();
    QObject::connect(file, &FileService::chatResourceProgress, file,
        [this](const QString &, const QString &uniqueId, qint64 trans, qint64 total) {
            if (_video_by_thumb.contains(uniqueId))
                return; //首帧资源只用于预览，不占消息进度
            UserMgr::GetInstance()->UpdateUploadProgress(uniqueId, trans, total);
        });
    QObject::connect(file, &FileService::chatResourceFinished, file,
        [this](const QString &name, const QString &uniqueId) {
            auto thumb = _video_by_thumb.find(uniqueId);
            if (thumb != _video_by_thumb.end()) {
                _video_by_thumb.erase(thumb);
                sendVideoRequest(uniqueId, name); //首帧已落盘，可以发 4013 了
                return;
            }
            UserMgr::GetInstance()->FinishResourceUpload(uniqueId);
        });
    QObject::connect(file, &FileService::chatResourceFailed, file,
        [this](const QString &, const QString &uniqueId, int) {
            auto thumb = _video_by_thumb.find(uniqueId);
            if (thumb != _video_by_thumb.end()) {
                _video_by_thumb.erase(thumb);
                auto pending = _pending_videos.constFind(uniqueId);
                if (pending != _pending_videos.constEnd()) {
                    auto message = UserMgr::GetInstance()->FindMessageByUniqueId(uniqueId);
                    if (message)
                        message->_thumb_name.clear(); //首帧没上传成功，通知里不要带无效资源名
                }
                sendVideoRequest(uniqueId, QString());
                return;
            }
            UserMgr::GetInstance()->FailResourceUpload(uniqueId);
        });

    //下载结果由资源网络线程发出，用 qApp 做上下文排队回主线程再改消息数据
    auto *file_tcp = FileTcpMgr::GetInstance().get();
    //资源状态有变化时，在业务对象的线程中更新进度。
    QObject::connect(file_tcp, &FileTcpMgr::sig_download_progress, qApp,
        [this](const QString &name, qint64 current, qint64 total) {
            const auto it = _chat_downloads.constFind(name);
            if (it == _chat_downloads.constEnd() || it->thumb)
                return; //头像与视频首帧不动消息进度
            UserMgr::GetInstance()->UpdateDownloadProgress(it->name, current, total, it->sender);
        });
    QObject::connect(file_tcp, &FileTcpMgr::sig_download_finished, qApp,
        [this](const QString &name, const QString &path) {
            const auto it = _chat_downloads.find(name);
            if (it != _chat_downloads.end()) {
                const ChatDownload task = it.value();
                _chat_downloads.erase(it); //移除下载任务。
                if (task.thumb) {
                    UserMgr::GetInstance()->SetVideoThumb(
                        task.name, path, QImageReader(path).size(), task.sender);
                } else if (task.type == ChatMsgType::Image) {
                    QSize pixel;
                    const auto localName = localResourceName(task.sender, task.name);
                    const QString thumb = EnsureImageThumbnail(localName, &pixel);
                    if (thumb.isEmpty())
                        UserMgr::GetInstance()->FailResourceDownload(task.name, task.sender);
                    else
                        UserMgr::GetInstance()->FinishResourceDownload(
                            task.name, ImageCachePath(localName), thumb, pixel, task.sender);
                } else {
                    UserMgr::GetInstance()->FinishResourceDownload(
                        task.name, path, {}, {}, task.sender);
                }
            }
            pumpDownloads(); //腾出一个并发位，继续下一张
        });
    QObject::connect(
        file_tcp, &FileTcpMgr::sig_download_failed, qApp, [this](const QString &name, int) {
            const auto it = _chat_downloads.find(name);
            if (it != _chat_downloads.end()) {
                const ChatDownload task = it.value();
                _chat_downloads.erase(it); //移除下载任务。
                if (!task.path.isEmpty())
                    QFile::remove(task.path); //半截文件不能留，重试时从第一片覆盖
                if (!task.thumb)
                    UserMgr::GetInstance()->FailResourceDownload(task.name, task.sender);
            }
            pumpDownloads();
        });
    //把断开事件交给会话层。
    QObject::connect(file_tcp, &FileTcpMgr::sig_connection_closed, qApp, [this] {
        //资源连接断开后这些下载不会再有回包，清掉记录并删掉半截文件
        for (auto it = _chat_downloads.constBegin(); it != _chat_downloads.constEnd(); ++it) {
            UserMgr::GetInstance()->RemoveDownloadFile(it.key());
            if (!it.value().path.isEmpty())
                QFile::remove(it.value().path);
            if (!it.value().thumb)
                UserMgr::GetInstance()->FailResourceDownload(it->name, it->sender);
        }
        _chat_downloads.clear(); //清空下载任务。
        _download_queue.clear(); //重连后由 RetryImageDownloads 按消息重新排队
    });
    //登录时图片通知可能先于资源连接到达，连接就绪后统一补发一次；
    //排到事件循环末尾，确保 FileService 已经把 _connected 置为 true
    QObject::connect(file_tcp, &FileTcpMgr::sig_con_success, qApp, [this](bool success) {
        if (success)
            QTimer::singleShot(0, qApp, [this] { RetryImageDownloads(); });
    });
    auto *tcp = TcpMgr::GetInstance().get();
    QObject::connect(tcp, &TcpMgr::sig_mark_read_rsp, qApp, [this](const QJsonObject &data) {
        const qint64 threadId = data.value("thread_id").toInteger();
        const qint64 messageId = data.value("message_id").toInteger();
        if (threadId > 0 && messageId > 0 && data.value("error").toInt(-1) == 0) {
            if (_read_pending.value(threadId) <= messageId)
                _read_pending.remove(threadId);
            _read_confirmed[threadId] = qMax(_read_confirmed.value(threadId), messageId);
        }
    });
    //把断开事件交给会话层。
    QObject::connect(tcp, &TcpMgr::sig_connection_closed, qApp, [this] { _read_pending.clear(); });
    //换账号前把上一个账号的待上传图、在途下载和排队任务一起作废，
    //否则新账号可能继续按旧资源名下载，文件会落到新账号目录里
    QObject::connect(UserMgr::GetInstance().get(), &UserMgr::SessionCleared,
        UserMgr::GetInstance().get(), [this] {
            _pending_images.clear(); //清空待上传任务表。
            _pending_resources.clear(); //清空待上传任务表。
            _pending_videos.clear();
            for (const auto &job : std::as_const(_media_jobs))
                job->store(true);
            _media_jobs.clear();
            _media_pool.clear();
            _video_by_thumb.clear();
            _read_confirmed.clear();
            _read_presented.clear();
            _read_pending.clear();
            for (auto it = _chat_downloads.constBegin(); it != _chat_downloads.constEnd(); ++it) {
                UserMgr::GetInstance()->RemoveDownloadFile(it.key());
                if (!it.value().path.isEmpty())
                    QFile::remove(it.value().path);
            }
            _chat_downloads.clear(); //清空下载任务。
            _download_queue.clear(); //清空下载任务。
        });
}

//只有当前正在阅读的会话才上报已读；游标从实际加载的消息中取
void ChatService::MarkSessionRead(qint64 threadId, qint64 presentedId)
{
    auto *mgr = UserMgr::GetInstance().get();
    if (threadId <= 0 || threadId != mgr->ActiveThread() ||
        !SessionService::GetInstance()->isReady())
        return;

    if (presentedId > 0)
        _read_presented[threadId] = qMax(_read_presented.value(threadId), presentedId);
    const qint64 lastId = _read_presented.value(threadId);
    //比较消息号，避免旧回执把游标向后改。
    if (lastId > 0 && lastId >= mgr->LastMessageId(threadId))
        mgr->ClearThreadUnread(threadId);
    if (lastId <= 0 || _read_confirmed.value(threadId) >= lastId ||
        _read_pending.value(threadId) >= lastId)
        return;
    sendReadCursor(threadId, lastId, true);
}

void ChatService::sendReadCursor(qint64 threadId, qint64 lastId, bool retry)
{
    _read_pending[threadId] = lastId;
    const int uid = UserMgr::GetInstance()->GetUid();
    QTimer::singleShot(5000, qApp, [this, uid, threadId, lastId, retry] {
        if (UserMgr::GetInstance()->GetUid() == uid && _read_pending.value(threadId) == lastId) {
            _read_pending.remove(threadId);
            if (retry && SessionService::GetInstance()->isReady())
                sendReadCursor(threadId, lastId, false);
        }
    });

    QJsonObject frame;
    frame["thread_id"] = threadId;
    frame["message_id"] = lastId;
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_MARK_READ_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}

//撤回：只发消息号，会话与对方由服务端按库里记录确定
void ChatService::RecallMessage(qint64 messageId)
{
    if (messageId <= 0)
        return;
    QJsonObject frame;
    frame["message_id"] = messageId;
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_RECALL_MSG_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}
