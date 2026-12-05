#include "filetcpmgr.h"

#include "core/log.h"
#include "core/state/usermgr.h"
#include "network/types.h"
#include "protocol/Protocol.h"

#include <QAbstractSocket>
#include <QByteArray>
#include <QDataStream>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QLoggingCategory>
#include <QObject>
#include <QSslError>
#include <QString>
#include <QThread>

//资源通道解析 2 字节消息号和 4 字节帧长度。文件内容按分片读写，回包决定续发或暂停。

namespace {
constexpr int MaxCwnd = 8; //拥塞窗口：聊天图片最多8片在途，头像固定1片

QJsonObject parseObject(const QByteArray &data)
{
    const QJsonDocument document = QJsonDocument::fromJson(data);
    return document.isObject() ? document.object() : QJsonObject{};
}

//资源包体统一是「4 字节头长 + JSON 头 + 数据段」：上传与下载带分片，
//续传同步与下载请求只有头。收发各只有一套拼装/拆解逻辑
QByteArray buildBody(const QJsonObject &header, const QByteArray &payload = QByteArray())
{
    const QByteArray json = QJsonDocument(header).toJson(QJsonDocument::Compact);
    QByteArray body;
    body.reserve(4 + json.size() + payload.size());
    const quint32 header_len = static_cast<quint32>(json.size());
    body.append(static_cast<char>((header_len >> 24) & 0xFF)); //追加到消息包体。
    body.append(static_cast<char>((header_len >> 16) & 0xFF)); //追加到消息包体。
    body.append(static_cast<char>((header_len >> 8) & 0xFF));
    body.append(static_cast<char>(header_len & 0xFF)); //追加到消息包体。
    body.append(json); //追加到消息包体。
    body.append(payload);
    return body;
}

//拆帧失败说明流已经错位或服务端回了非法帧
bool splitFrame(const QByteArray &data, QJsonObject &header, QByteArray &payload)
{
    if (data.size() < 4)
        return false;
    const auto *raw = reinterpret_cast<const unsigned char *>(data.constData());
    const quint32 header_len = (static_cast<quint32>(raw[0]) << 24) |
                               (static_cast<quint32>(raw[1]) << 16) |
                               (static_cast<quint32>(raw[2]) << 8) | static_cast<quint32>(raw[3]);
    if (header_len == 0 || header_len > 8192 || 4 + static_cast<qint64>(header_len) > data.size())
        return false;
    header = parseObject(data.mid(4, static_cast<int>(header_len)));
    if (header.isEmpty())
        return false;
    payload = data.mid(4 + static_cast<int>(header_len));
    return true;
}
}

FileTcpMgr::FileTcpMgr()
{
    registerMetaType(); //ReqId要跨线程排队

    //明文连接可直接同步资源，TLS 连接等 encrypted 通知。
    auto on_transport_ready = [this]() {
        qCDebug(lcNet) << "[file-tcp] connected";
        emit sig_con_success(true); //交给FileService决定是否开始同步
    };
    QObject::connect(&_socket, &QTcpSocket::connected, this, [this, on_transport_ready]() {
        if (tcp_tls_enabled)
            return; //等 encrypted
        on_transport_ready();
    });
    QObject::connect(&_socket, &QSslSocket::encrypted, this, on_transport_ready);
    QObject::connect(
        &_socket, &QSslSocket::sslErrors, this, [this](const QList<QSslError> &errors) {
            const QString reason = errors.isEmpty() ? QStringLiteral("TLS handshake failed")
                                                    : errors.first().errorString();
            qCWarning(lcNet) << "[file-tcp] tls error:" << reason;
            emit sig_con_failed(reason);
        });

    //RemoteHostClosedError 是对端正常断开，交给 disconnected 处理，避免重复报错
    QObject::connect(
        &_socket, &QAbstractSocket::errorOccurred, this, [this](QAbstractSocket::SocketError err) {
            if (err == QAbstractSocket::RemoteHostClosedError)
                return; //正常断开不算连接失败
            qCWarning(lcNet) << "[file-tcp] connect error:" << err << _socket.errorString();
            emit sig_con_failed(_socket.errorString()); //界面显示具体原因
        });

    //资源帧使用 2 字节消息号和 4 字节包体长度。
    QObject::connect(&_socket, &QTcpSocket::readyRead, this, [this]() {
        _buffer.append(_socket.readAll()); //TCP可能一次给半包，先全收进缓冲
        forever {
            if (!_b_recv_pending) {
                if (_buffer.size() < wire::fileHeaderBytes)
                    return; //包头未满，等待下一次 readyRead

                //从当前缓冲区的首字节重新读头，避免沿用上一帧的流位置。
                QDataStream stream(_buffer.left(wire::fileHeaderBytes));
                stream.setByteOrder(QDataStream::BigEndian); //与服务器网络序一致
                stream >> _message_id >> _message_len;
                _buffer.remove(0, wire::fileHeaderBytes);

                //资源帧允许64KB分片，长度字段是4字节；超过上限说明流已经错位，直接断开
                if (_message_len == 0 || _message_len > wire::fileFrameBytes) {
                    qCWarning(lcNet) << "[file-tcp] invalid frame length" << _message_len;
                    slot_close_connection();
                    return;
                }
            }

            if (_buffer.size() < static_cast<int>(_message_len)) {
                _b_recv_pending = true; //头已读出，下次继续等本帧包体
                return;
            }

            _b_recv_pending = false;
            const QByteArray body = _buffer.left(static_cast<int>(_message_len));
            _buffer.remove(0, static_cast<int>(_message_len)); //保留后续帧的字节
            handleMsg(ReqId(_message_id), static_cast<int>(_message_len), body);
        }
    });

    //断开时丢弃未发完的队列，避免重连后把上一连接的分片发到新连接
    QObject::connect(&_socket, &QTcpSocket::disconnected, this, [this]() {
        resetRecvState();
        _send_queue.clear();
        _current_block.clear();
        _bytes_sent = 0;
        _pending = false;
        emit sig_connection_closed(); //FileService据此把_connected置false
    });

    //外部调用都在主线程，统一通过信号排队到本对象所在线程执行
    QObject::connect(
        this, &FileTcpMgr::sig_connect_resource, this, &FileTcpMgr::slot_connect_resource); //建连
    QObject::connect(this, &FileTcpMgr::sig_send_data, this, &FileTcpMgr::slot_send_data); //发送
    QObject::connect(
        this, &FileTcpMgr::sig_close_connection, this, &FileTcpMgr::slot_close_connection); //关闭
    QObject::connect(
        this, &FileTcpMgr::sig_start_upload, this, &FileTcpMgr::slot_start_upload); //开始上传
    QObject::connect(
        this, &FileTcpMgr::sig_start_download, this, &FileTcpMgr::slot_start_download); //开始下载
    QObject::connect(this, &FileTcpMgr::sig_resume_download, this,
        &FileTcpMgr::slot_resume_download); //暂停后继续

    //发送队列：一次write可能只写出一部分，必须等bytesWritten确认后再写剩余字节
    QObject::connect(&_socket, &QTcpSocket::bytesWritten, this, [this](qint64 bytes) {
        _bytes_sent += bytes; //累计已写出字节
        if (_bytes_sent < _current_block.size()) {
            _socket.write(_current_block.mid(_bytes_sent)); //只补没写完的尾部
            return;
        }

        if (_send_queue.isEmpty()) {
            _current_block.clear(); //当前块完成，队列也空了
            _bytes_sent = 0; //下一帧从第一个字节开始写。
            _pending = false; //本轮写入结束。下一个待发帧可以重新启动写入。
            return;
        }

        _current_block = _send_queue.dequeue(); //取下一帧
        _bytes_sent = 0; //下一帧从第一个字节开始写。
        _pending = true; //记录当前已有写入，避免再次从同一位置发送。
        _socket.write(_current_block);
    });

    initHandlers();
}

FileTcpMgr::~FileTcpMgr() = default;

void FileTcpMgr::registerMetaType()
{
    qRegisterMetaType<ReqId>("ReqId"); //资源线程信号传递消息编号前，先登记该类型。
}

void FileTcpMgr::MoveToThread(QThread *thread)
{
    if (!thread)
        return;
    moveToThread(thread);
    _socket.moveToThread(thread); //把 QObject 的事件和槽交给指定线程。
}

void FileTcpMgr::ConnectToServer(const QString &host, int port)
{
    emit sig_connect_resource(host, port); //把文件服务端点交给独立的资源网络线程。
}

void FileTcpMgr::SendData(ReqId reqId, const QByteArray &data)
{
    emit sig_send_data(reqId, data);
}

void FileTcpMgr::CloseConnectionAsync()
{
    emit sig_close_connection(); //由资源线程停止收发并释放该连接的缓冲。
}

void FileTcpMgr::StartUpload(const QString &md5)
{
    emit sig_start_upload(md5); //按任务键向资源线程发起上传，续传位置在那边同步。
}

void FileTcpMgr::StartDownload(const QString &name)
{
    emit sig_start_download(name); //下载使用登记好的任务键，并从该任务的当前分片继续。
}

void FileTcpMgr::ResumeDownload(const QString &name)
{
    emit sig_resume_download(name); //已写入的分片不再重发，从下一片继续
}

void FileTcpMgr::slot_connect_resource(QString host, int port)
{
    _host = host; //地址来自登录回包的res_host
    _port = static_cast<quint16>(port); //端口来自res_port，转成16位
    slot_close_connection(); //先清掉上一个账号的缓冲与在途帧
    if (tcp_tls_enabled)
        _socket.connectToHostEncrypted(_host, _port); //加密连接：encrypted 之后才算可用
    else
        _socket.connectToHost(_host, _port); //异步建连，结果由connected信号通知
}

void FileTcpMgr::resetRecvState()
{
    _buffer.clear(); //旧连接的残留数据会让新连接的帧头解析错位
    _b_recv_pending = false; //回到等待6字节头的状态
    _message_id = 0; //清掉半包解析出的ID
    _message_len = 0; //长度也要归零，否则会按旧长度等包体
}

void FileTcpMgr::slot_close_connection()
{
    _socket.abort(); //立即丢弃内核缓冲，不等待未发完的分片
    resetRecvState(); //接收状态与旧连接一起丢弃
    _send_queue.clear(); //未发出的帧一律作废
    _current_block.clear(); //正在写的帧也作废
    _bytes_sent = 0; //部分写入计数归零
    _pending = false; //释放发送通道，新连接可重新起一帧
}

void FileTcpMgr::slot_send_data(ReqId reqId, QByteArray dataBytes)
{
    //只在本线程碰socket；未连接或包体超限时直接丢弃，不排队等重连
    if (_socket.state() != QAbstractSocket::ConnectedState ||
        dataBytes.size() > wire::fileFrameBytes) {
        qCWarning(lcNet) << "[file-tcp] cannot send frame" << reqId;
        return;
    }

    QByteArray block; //完整帧 = 2字节ID + 4字节长度 + 包体（JSON 头 + 原始分片）
    QDataStream out(&block, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::BigEndian); //与ResourceServer的网络序一致
    out << static_cast<quint16>(reqId) << static_cast<quint32>(dataBytes.size()); //长度只算包体
    block.append(dataBytes); //包体紧跟头部

    //同一时刻只允许一片在途，服务器按seq推进，乱序会被判为跳号
    if (_pending) {
        _send_queue.enqueue(block); //排到bytesWritten之后再写
        return;
    }

    _current_block = block; //保存整帧，write可能只发出一部分
    _bytes_sent = 0; //已写字节从零开始计
    _pending = true; //占用发送通道
    _socket.write(_current_block); //异步写，剩余字节在bytesWritten里补
}

//窗口只统计已经发出且尚未确认的分片。确认回包不要求和发送顺序完全一致。
void FileTcpMgr::sendWindow(const QString &md5)
{
    auto info = UserMgr::GetInstance()->GetUploadFile(md5); //按md5取本次上传的本地状态
    if (!info)
        return; //记录已移除说明任务取消，迟到回包不再发片
    if (info->_paused.load())
        return; //视频/文件被用户暂停，窗口里的分片回完后停住等继续

    if (info->_max_seq <= 0) //正常路径在开始/Sync时已算好，这里兜底
        info->_max_seq =
            static_cast<int>((info->_total_size + wire::fileChunkBytes - 1) / wire::fileChunkBytes);

    //头像要精确显示进度、支持暂停，保持逐片确认；聊天图片等通用资源用拥塞窗口
    const int cwnd =
        info->_req_id == ID_UPLOAD_HEAD_ICON_REQ || info->_confirmed_seq == 0 ? 1 : MaxCwnd;

    QFile file(info->_path);
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lcNet) << "[file-tcp] open upload file failed:" << info->_path;
        UserMgr::GetInstance()->RemoveUploadFile(md5);
        emit sig_upload_failed(info->_name, info->_unique_id, 1); //文件被删或权限变化，按失败收尾
        return;
    }

    bool failed = false;
    //窗口里已发出的分片不重复发；只补到 cwnd 个在途，读文件和组包都在本线程完成
    while (info->_flighting.size() < cwnd && info->_seq < info->_max_seq) {
        const int seq = info->_seq + 1;
        const qint64 offset = static_cast<qint64>(seq - 1) * wire::fileChunkBytes;
        const qint64 remain = info->_total_size - offset;
        if (remain <= 0)
            break;
        if (!file.seek(offset)) {
            failed = true;
            break;
        }

        const QByteArray buffer =
            file.read(static_cast<qint64>(qMin<qint64>(wire::fileChunkBytes, remain)));
        if (buffer.isEmpty()) {
            failed = true;
            break;
        }

        //服务器按 (seq-1)*wire::fileChunkBytes + 本片长度 校验偏移，last 只在最后一片置 1
        const qint64 trans_size = offset + buffer.size();
        const bool last = trans_size >= info->_total_size;

        QJsonObject frame;
        frame["uid"] = info->_uid; //上传者，服务器据此建<uid>目录
        frame["token"] = UserMgr::GetInstance()->GetToken(); //首片校验，后续按连接身份
        frame["md5"] = info->_upload_key; //续传键
        frame["digest"] = info->_md5;
        frame["name"] = info->_name; //资源名
        frame["seq"] = seq;
        frame["trans_size"] = static_cast<double>(trans_size); //JSON用double传大整数
        frame["total_size"] = static_cast<double>(info->_total_size);
        frame["last"] = last ? 1 : 0;
        //聊天图片带消息信息，服务器最后一片写完后回写 chat_message.status
        frame["message_id"] = static_cast<double>(info->_chat_msg_id);
        if (info->_chat_msg_id > 0) {
            frame["touid"] = info->_touid;
            frame["thread_id"] = static_cast<double>(info->_thread_id);
            frame["thread_type"] = info->_thread_type;
            frame["unique_id"] = info->_unique_id;
        }

        info->_seq = seq; //已发出的序号
        info->_flighting.insert(seq); //等服务器确认

        //请求体：4 字节头长（网络序）+ JSON 头 + 原始分片
        SendData(info->_req_id, buildBody(frame, buffer));
    }
    file.close();

    if (failed) {
        UserMgr::GetInstance()->RemoveUploadFile(md5);
        emit sig_upload_failed(info->_name, info->_unique_id, 1); //本地文件读不出来，整次上传结束
    }
}

void FileTcpMgr::slot_start_upload(QString md5)
{
    auto info = UserMgr::GetInstance()->GetUploadFile(md5); //上传记录由FileService先登记
    if (!info)
        return; //记录被清掉说明任务已取消，不再发片

    info->_seq = 0; //从头开始，服务器seq=1会重新建进度
    info->_trans_size = 0; //本地进度归零
    info->_confirmed_seq = 0;
    info->_max_seq =
        static_cast<int>((info->_total_size + wire::fileChunkBytes - 1) / wire::fileChunkBytes);
    info->_flighting.clear();
    info->_acked.clear();
    sendWindow(md5); //先填满窗口
}

void FileTcpMgr::SendJson(const ReqId &id, const QJsonObject &header)
{
    SendData(id, buildBody(header)); //与带分片的请求同一种包体，只是数据段为空
}

//一次只请求一个下载分片，写完结果才能推进下一片的偏移。
void FileTcpMgr::sendDownloadRequest(const QString &name, int seq)
{
    auto info = UserMgr::GetInstance()->GetDownloadFile(name); //按资源名取本地下载状态
    if (!info)
        return; //任务已被取消，迟到回包不再继续要片

    QJsonObject frame; //下载请求不带数据，只声明要哪个文件的第几片
    frame["uid"] = UserMgr::GetInstance()->GetUid(); //当前登录者，用于token校验
    frame["token"] = UserMgr::GetInstance()->GetToken(); //首片绑定连接身份
    frame["owner_uid"] = info->_owner_uid; //文件归属者，服务器据此拼<uid>/<name>路径
    frame["name"] = info->_name;
    frame["message_id"] = info->_message_id;
    if (!info->_request_key.isEmpty())
        frame["download_key"] = info->_request_key;
    frame["seq"] = seq > 0 ? seq : info->_seq; //期望的分片序号，服务器按偏移读取
    SendData(ID_DOWN_LOAD_FILE_REQ, buildBody(frame)); //投递到网络线程
}

void FileTcpMgr::slot_start_download(QString name)
{
    sendDownloadRequest(name); //_seq登记时已置1，从第一片开始拉
}

//暂停时仍会收完当前在途片；继续时按已写到的序号请求下一片，避免重复追加
void FileTcpMgr::slot_resume_download(QString name)
{
    auto info = UserMgr::GetInstance()->GetDownloadFile(name);
    if (!info)
        return;
    info->_paused.store(false); //将这个跨线程标志提交给其他执行路径观察。
    const int next = info->_current_size > 0 ? info->_seq + 1 : 1;
    sendDownloadRequest(name, next);
}

void FileTcpMgr::initHandlers()
{
    //上传回包：服务器已经写盘，trans_size 可以直接作为下一片的起点。
    //头像和通用文件共用同一处理，响应ID不同但字段一致。
    auto uploadResponse = [this](ReqId, int, QByteArray data) {
        QJsonObject object;
        QByteArray payload;
        if (!splitFrame(data, object, payload)) {
            emit sig_upload_failed(QString(), {}, 1);
            return;
        }

        const int error = object.value("error").toInt(1);
        const QString md5 = object.value("md5").toString();
        auto info = UserMgr::GetInstance()->GetUploadFile(md5);
        const QString name = object.value("name").toString(info ? info->_name : QString());

        //服务器拒绝时不要继续发下一片，交给 FileService 结束本次上传并提示
        if (error != 0) {
            UserMgr::GetInstance()->RemoveUploadFile(md5); //失败后清记录，重发同一内容能从头开始
            emit sig_upload_failed(name, info ? info->_unique_id : QString(), error);
            return;
        }
        if (!info)
            return;

        if (object.value("complete").toBool()) {
            UserMgr::GetInstance()->RemoveUploadFile(md5);
            emit sig_upload_finished(name, info->_unique_id);
            return;
        }

        //窗口确认：把 seq 从在途集合移到已确认集合，连续段向前推进
        const int seq = object.value("seq").toInt(info->_seq);
        const qint64 total_size = object.value("total_size").toVariant().toLongLong();
        if (total_size > 0)
            info->_total_size = total_size;
        if (seq > 0) {
            info->_flighting.remove(seq);
            if (seq > info->_confirmed_seq)
                info->_acked.insert(seq);
        }
        while (info->_acked.remove(info->_confirmed_seq + 1))
            ++info->_confirmed_seq;

        //进度只按连续确认的分片计算，乱序回包不会让进度条来回跳
        info->_trans_size = qMin<qint64>(
            static_cast<qint64>(info->_confirmed_seq) * wire::fileChunkBytes, info->_total_size);
        emit sig_upload_progress(name, info->_unique_id, info->_trans_size, info->_total_size);

        if ((info->_max_seq > 0 && info->_confirmed_seq >= info->_max_seq) ||
            info->_trans_size >= info->_total_size) {
            info->_trans_size = info->_total_size;
            UserMgr::GetInstance()->RemoveUploadFile(md5);
            emit sig_upload_finished(name, info->_unique_id);
            return;
        }

        //头像窗口为1，暂停后不再补发；聊天图片不受头像暂停影响
        if (info->_req_id == ID_UPLOAD_HEAD_ICON_REQ && UserMgr::GetInstance()->UploadPaused())
            return;
        sendWindow(md5); //窗口空出位置，继续补发
    };

    _handlers[ID_UPLOAD_HEAD_ICON_RSP] = uploadResponse; //注册头像上传回包的接收处理。
    _handlers[ID_UPLOAD_FILE_RSP] = uploadResponse; //注册文件上传回包的接收处理。

    //续传同步回包：暂停/重连后先确认服务器实际写到哪一片，再决定从哪继续
    _handlers[ID_SYNC_FILE_RSP] = [this](ReqId, int, QByteArray data) {
        QJsonObject object;
        QByteArray payload;
        if (!splitFrame(data, object, payload)) {
            emit sig_upload_failed(QString(), {}, 1);
            return;
        }

        const QString md5 = object.value("md5").toString();
        auto info = UserMgr::GetInstance()->GetUploadFile(md5);
        if (!info)
            return;

        const int error = object.value("error").toInt(1);
        if (error == ResourceError::FileNotExists) {
            //服务器已经丢了这次传输（例如Redis过期），只能从第一片重新开始
            info->_seq = 0;
            info->_trans_size = 0; //设置已确认字节数。
            info->_confirmed_seq = 0;
        } else if (error != 0) {
            emit sig_upload_failed(info->_name, info->_unique_id, error);
            return;
        } else {
            //服务器的seq是已落盘的最后一片，本地从seq+1继续
            info->_seq = object.value("seq").toInt(info->_seq);
            info->_confirmed_seq = info->_seq;
            //取出本次处理用的已确认字节数。
            info->_trans_size = object.value("trans_size").toVariant().toLongLong();
            const qint64 total = object.value("total_size").toVariant().toLongLong();
            if (total > 0)
                info->_total_size = total;
        }
        info->_max_seq =
            static_cast<int>((info->_total_size + wire::fileChunkBytes - 1) / wire::fileChunkBytes);
        info->_flighting.clear();
        info->_acked.clear();

        emit sig_upload_progress(
            info->_name, info->_unique_id, info->_trans_size, info->_total_size);

        if (info->_trans_size >= info->_total_size) {
            UserMgr::GetInstance()->RemoveUploadFile(md5);
            emit sig_upload_finished(info->_name, info->_unique_id);
            return;
        }
        if (info->_req_id == ID_UPLOAD_HEAD_ICON_REQ && UserMgr::GetInstance()->UploadPaused())
            return;
        sendWindow(md5);
    };

    //下载回包：seq=1 覆盖写，其余追加；写到 is_last 才通知业务层，
    //这样调用方读到的本地文件一定是完整的。
    _handlers[ID_DOWN_LOAD_FILE_RSP] = [this](ReqId, int, QByteArray data) {
        QJsonObject object;
        QByteArray chunk;
        if (!splitFrame(data, object, chunk)) {
            emit sig_download_failed(QString(), 1);
            return;
        }

        const QString name = object.value("download_key").toString(object.value("name").toString());
        auto info = UserMgr::GetInstance()->GetDownloadFile(name);
        if (!info)
            return;

        const int error = object.value("error").toInt(1);
        if (error != 0) {
            UserMgr::GetInstance()->RemoveDownloadFile(name);
            emit sig_download_failed(name, error);
            return;
        }

        const int seq = object.value("seq").toInt();
        const qint64 offset = (static_cast<qint64>(seq) - 1) * wire::fileChunkBytes;
        const qint64 current = object.value("current_size").toInteger();
        const qint64 total = object.value("total_size").toInteger();
        const bool last = object.value("is_last").toBool();
        //回包必须接在上一片之后。缺片或截断的文件不能交给解码器。
        if (seq <= 0 || offset != info->_current_size || chunk.isEmpty() ||
            chunk.size() > wire::fileChunkBytes || current != offset + chunk.size() ||
            current > total || last != (current == total) ||
            (!last && chunk.size() != wire::fileChunkBytes) ||
            (info->_total_size > 0 && info->_total_size != total)) {
            UserMgr::GetInstance()->RemoveDownloadFile(name);
            emit sig_download_failed(name, ResourceError::FileDataInvalid);
            return;
        }

        //首片覆盖旧的临时文件，后续分片按服务端偏移依次追加。
        QDir().mkpath(QFileInfo(info->_client_path).absolutePath());
        QFile file(info->_client_path);
        QIODevice::OpenMode mode = QIODevice::WriteOnly;
        if (seq != 1)
            mode |= QIODevice::Append;
        if (!file.open(mode) || file.write(chunk) != chunk.size()) {
            UserMgr::GetInstance()->RemoveDownloadFile(name);
            emit sig_download_failed(name, 1);
            return;
        }
        file.close();

        info->_seq = seq;
        info->_current_size = current;
        info->_total_size = total;
        emit sig_download_progress(name, info->_current_size, info->_total_size);

        if (last) {
            const QString path = info->_client_path;
            UserMgr::GetInstance()->RemoveDownloadFile(name);
            emit sig_download_finished(name, path);
            return;
        }

        //继续下一片；暂停后保留当前偏移与半截文件，等 ResumeDownload 从下一片续传
        if (info->_paused.load())
            return;
        info->_seq = seq + 1;
        sendDownloadRequest(name);
    };
}

void FileTcpMgr::handleMsg(ReqId id, int len, QByteArray data)
{
    auto iter = _handlers.find(id); //按消息ID找回调表
    if (iter == _handlers.end()) { //未知ID只记日志，不影响后续帧解析
        qCDebug(lcNet) << "[file-tcp] no handler for id" << id;
        return;
    }
    iter.value()(id, len, data); //len仅作校验提示，包体已由接收循环完整切出
}
