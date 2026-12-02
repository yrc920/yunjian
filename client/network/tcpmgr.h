#ifndef TCPMGR_H
#define TCPMGR_H

#include "core/state/chatdata.h"
#include "core/state/userdata.h"
#include "core/singleton.h"
#include "network/types.h"

#include <functional>
#include <memory>
#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QQueue>
#include <QSslSocket>
#include <QString>
#include <QThread>
//聊天长连接、收发缓冲和消息分发都由网络线程处理。
class TcpMgr : public QObject, public Singleton<TcpMgr>, public std::enable_shared_from_this<TcpMgr>
{
    Q_OBJECT

public:
    ~TcpMgr(); //析构前由 TcpThread 停止套接字所在的事件循环。
    //由TcpThread在线程启动后调用：QObject与成员socket都要跟随到网络线程
    void MoveToThread(QThread *thread);

    //socket 是私有成员，不能跨线程直接操作；连接与关闭统一走信号
    //把网关给出的聊天地址交给网络线程。此时只连 TCP，聊天登录另发请求。
    void ConnectToServer(const ServerInfo &info);
    void CloseConnectionAsync(); //投递主动关闭请求，退出账号和换连接都走这里。

private:
    friend class Singleton<TcpMgr>; //使基类创建实例时可以访问私有构造函数
    TcpMgr(); //建立套接字事件、线程间信号槽和回包处理表。
    void initHandlers();
    void handleMsg(ReqId id, int len, QByteArray data); //处理消息的函数
    void registerMetaType(); //注册跨线程信号携带的自定义类型
    void resetRecvState(); //清空半包缓冲与解析游标，断开连接时必须调用

    QSslSocket _socket; //明文与 TLS 都走它，必须与TcpMgr在同一线程
    QString _host; //服务器地址
    uint16_t _port; //服务器端口
    QByteArray _buffer; //接收数据的缓冲区
    bool _b_recv_pending; //是否正在等待接收完整消息的标志
    quint16 _message_id; //当前消息的ID
    quint16 _message_len; //当前消息的长度
    //消息ID到处理函数的映射
    QMap<ReqId, std::function<void(ReqId id, int len, QByteArray data)>> _handlers;

    //发送队列：socket.write可能因缓冲区满返回-1，统一由bytesWritten续写
    QQueue<QByteArray> _send_queue;
    QByteArray _current_block; //当前还没有交完给套接字的协议帧。
    qint64 _bytes_sent = 0; //当前帧中已经交给套接字的字节数。
    bool _pending = false; //有一轮发送正在推进，后续请求只入队。
    //区分主动重连与对端断开：主动close不应被会话层当成登录失败
    bool _manual_close = false;

public slots:
    void slot_tcp_connect(ServerInfo info); //连接服务器的槽函数
    void slot_send_data(ReqId reqId, QByteArray data); //发送数据的槽函数
    void CloseConnection(); //实际关闭socket，只在网络线程执行

signals:
    void sig_connect_tcp(ServerInfo info); //请求连接，跨线程投递
    void sig_close_connection(); //请求关闭
    void sig_con_success(bool bsuccess); //连接成功的信号
    void sig_con_failed(const QString &message); //连接失败（DNS/拒绝/超时），带可展示的原因
    void sig_send_data(ReqId reqId, QByteArray data);
    void sig_login_success(const QJsonObject &data); //聊天服务登录数据，由会话层接收
    void sig_login_failed(int); //登录失败的信号，参数为错误码
    void sig_user_search(std::shared_ptr<SearchInfo>); //用户搜索结果的信号
    void sig_friend_apply(std::shared_ptr<AddFriendApply>); //收到别人发来的好友申请
    void sig_add_friend_rsp(const QJsonObject &data); //3004 申请回执，失败也要交给界面判断
    void sig_auth_rsp(std::shared_ptr<AuthRsp>); //3008 别人通过我的申请
    //3007 我自己同意别人：与 3008 分开处理，我要跳进会话，对方只需要红点
    void sig_auth_friend_rsp(std::shared_ptr<AuthRsp>);
    void sig_text_chat_msg(std::shared_ptr<TextChatMsg>); //收到文本消息的信号
    void sig_chat_msg_failed(const QJsonObject &data); //4008 回执带错误，按 msgid 标失败
    void sig_friend_page(const QJsonObject &data); //好友列表分页回包。会话层用它继续取下一页。
    void sig_chat_threads(const QJsonObject &data); //4004 会话列表，含 load_more
    void sig_chat_messages(const QJsonObject &data); //4006 历史消息，含 load_more
    void sig_chat_img_rsp(const QJsonObject &data); //4011 图片消息回执，成功后才上传资源
    void sig_image_notify(const QJsonObject &data); //4012 对方图片已上传，开始下载
    void sig_resource_chat_rsp(const QJsonObject &data); //4014 视频/文件回执
    void sig_resource_notify(const QJsonObject &data); //4015 对方视频/文件已上传，等用户下载
    void sig_private_chat_created(const QJsonObject &data); //4002 建会话结果，error 由会话层判断
    void sig_profile_updated(const QJsonObject &data); //3017 本人资料修改结果，失败也回传
    void sig_friend_remark_updated(const QJsonObject &data); //3012 好友备注与标签修改结果
    void sig_profile_loaded(const QJsonObject &data); //3014 好友最新资料，失败也回传
    void sig_friend_profile_changed(const QJsonObject &data); //3015 好友资料变更推送
    void sig_mark_read_rsp(const QJsonObject &data); //4017 已读上报回包
    void sig_message_read(const QJsonObject &data); //4018 对端已读游标
    void sig_recall_rsp(const QJsonObject &data); //4020 撤回回包
    void sig_message_recalled(const QJsonObject &data); //4021 对端撤回
    void sig_delete_friend_rsp(const QJsonObject &data); //3010 删除好友回包
    //群聊：建群、群资料、群设置、成员操作与变更推送
    void sig_group_created(const QJsonObject &data); //5002 建群结果
    void sig_group_info(const QJsonObject &data); //5004 群资料与成员
    void sig_group_updated(const QJsonObject &data); //5006 群设置修改结果
    void sig_group_member_op(const QJsonObject &data); //5008 成员操作结果
    void sig_group_changed(const QJsonObject &data); //5009 群资料/成员/被移出/解散
    void sig_notify_offline(
        int reason); //收到服务器踢人消息：1 异地登录 / 2 登录过期 / 3 服务端下线
    void sig_logout_rsp(); //登出回包：服务端已吊销租约与令牌
    //心跳回执也携带会话同步摘要，可用于发现漏收的变更。
    void sig_heartbeat_ok(const QJsonObject &data);
    void sig_connection_closed(); //连接断开的信号
};

#endif // TCPMGR_H
