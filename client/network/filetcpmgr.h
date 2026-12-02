#ifndef FILETCPMGR_H
#define FILETCPMGR_H

#include "core/singleton.h"
#include "network/types.h"

#include <functional>
#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QQueue>
#include <QSslSocket>
#include <QString>
#include <QThread>

//资源服务器 TCP 连接：2 字节 ID + 4 字节长度，负责分片上传与下载
//每个分片都需要文件读写和进度确认，因此与聊天连接使用不同的线程和发送队列。

class FileTcpMgr : public QObject,
                   public Singleton<FileTcpMgr>,
                   public std::enable_shared_from_this<FileTcpMgr>
{
    Q_OBJECT

public:
    //释放资源通道的连接对象。线程退出顺序由 FileTcpThread 管理。
    ~FileTcpMgr();

    void MoveToThread(QThread *thread); //对象与成员socket一起迁移
    //把资源服务器的端点交给资源线程。连接就绪后再恢复等待中的传输。
    void ConnectToServer(const QString &host, int port);
    //发送已经组好的资源帧体，外层消息号和长度由网络线程填写。
    void SendData(ReqId reqId, const QByteArray &data);
    void SendJson(const ReqId &id, const QJsonObject &header); //只有头部的请求，数据段为空
    void CloseConnectionAsync(); //排队关闭资源连接并清理收发缓冲。
    void StartUpload(const QString &md5); //按md5取UploadFileInfo开始/续传
    void StartDownload(const QString &name); //按资源名取DownloadFileInfo开始下载
    void ResumeDownload(const QString &name); //暂停后从下一片继续

private:
    friend class Singleton<FileTcpMgr>;
    FileTcpMgr(); //安装套接字回调、线程间信号槽和资源回包处理表。

    void registerMetaType(); //注册排队信号使用的消息号类型。
    void initHandlers(); //将上传确认、续传进度及下载分片注册到对应的消息号。
    //查表处理读完的资源包。分片字段由各自的处理函数解释。
    void handleMsg(ReqId id, int len, QByteArray data);
    void resetRecvState(); //清空半包缓冲与解析游标，断开连接时必须调用
    void sendWindow(const QString &md5); //按拥塞窗口补发待确认分片
    void sendDownloadRequest(const QString &name, int seq = 0); //seq为0时使用记录里的当前片

    QSslSocket _socket; //明文与 TLS 都走它，必须与FileTcpMgr同线程
    QString _host; //当前资源服务器地址。
    quint16 _port = 0; //当前资源服务器端口。
    QByteArray _buffer; //半包缓存
    bool _b_recv_pending = false; //头部已解析，等待完整包体
    quint16 _message_id = 0; //已经读出帧头时，暂存待处理的资源消息号。
    quint32 _message_len = 0; //资源帧长度是4字节
    //按消息号保存回包处理函数。
    QMap<ReqId, std::function<void(ReqId id, int len, QByteArray data)>> _handlers;

    //发送队列：socket.write可能只写出一部分，由bytesWritten逐块推进
    QQueue<QByteArray> _send_queue; //等待发出的资源帧，按提交顺序发送。
    QByteArray _current_block; //正在交给套接字的帧，发送完成前保留缓冲。
    qint64 _bytes_sent = 0; //当前帧已写入套接字的字节数。
    bool _pending = false; //正在发送，或正等待 bytesWritten 继续发送。

public slots:
    //以下槽只在网络线程执行，外部通过同名信号排队进入
    //只在资源线程打开套接字。开启 TLS 时等握手完成再通知上层。
    void slot_connect_resource(QString host, int port);
    void slot_send_data(ReqId reqId, QByteArray data); //在资源线程加协议头，并加入发送队列。
    void slot_close_connection(); //关闭套接字，清掉属于该连接的半包和发送状态。
    void slot_start_upload(QString md5); //按上传记录同步服务端已有进度，再选择下一片。
    void slot_start_download(QString name); //发出新下载的第一片请求。
    void slot_resume_download(QString name); //使用本地已落盘的偏移继续请求分片。

signals:
    //请求类信号：由主线程发出，网络线程的槽接收
    //线程间的资源连接请求。
    void sig_connect_resource(QString host, int port);
    void sig_send_data(ReqId reqId, QByteArray data); //线程间的原始帧发送请求。
    void sig_close_connection(); //将主动关闭交给资源线程。
    void sig_start_upload(QString md5); //通知资源线程处理一个上传任务。
    void sig_start_download(QString name); //通知资源线程启动一个下载任务。
    void sig_resume_download(QString name); //通知资源线程接着写未完成的下载。

    //结果类信号：由网络线程发出，FileService 在主线程更新 UI
    //资源连接已可发请求。TLS 模式下也已完成握手。
    void sig_con_success(bool success);
    void sig_con_failed(const QString &message); //连接或握手失败。业务层决定提示内容和重试时机。
    void sig_connection_closed(); //通道断开，当前连接上的收发已经结束。
    //连续确认到的字节数发生变化。uniqueId 用于定位消息或头像任务。
    void sig_upload_progress(
        const QString &name, const QString &uniqueId, qint64 trans_size, qint64 total_size);
    //上传已经得到服务端完成确认，可以更新对应的本地状态。
    void sig_upload_finished(const QString &name, const QString &uniqueId);
    //本次上传收到错误或无法继续。error 保留原因供上层处理。
    void sig_upload_failed(const QString &name, const QString &uniqueId, int error);
    //下载进度来自本机已写入的字节数。
    void sig_download_progress(const QString &name, qint64 current_size, qint64 total_size);
    //最后一片已经写完。path 是可交给界面使用的文件。
    void sig_download_finished(const QString &name, const QString &path);
    //本次下载失败，由文件服务处理等待者和界面状态。
    void sig_download_failed(const QString &name, int error);
};

#endif // FILETCPMGR_H
