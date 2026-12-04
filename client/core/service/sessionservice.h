#ifndef SESSIONSERVICE_H
#define SESSIONSERVICE_H

#include "core/singleton.h"
#include "network/types.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QQueue>
#include <QSet>
#include <QString>
#include <QTimer>

//会话服务：建立长连接、完成聊天服务器登录、持有当前会话信息
//HTTP 登录成功后由 AuthService 交出 ServerInfo，这里负责连 TCP 并发登录帧。
//登录回包与通知由这里写入 UserMgr，会话就绪后才通知应用外壳进入聊天页。

class SessionService : public QObject, public Singleton<SessionService>
{
    Q_OBJECT

public:
    friend class Singleton<SessionService>;
    ~SessionService(); //停止会话定时器并释放与网络管理器的连接。

    void connectToChat(const ServerInfo &info); //连接聊天服务器并登录；同一时刻只保留最后一次请求
    void closeSession(); //主动断开（被踢或异常下线时调用）
    void logout(); //主动登出：先通知服务端吊销令牌，收到回包或超时后再断开

    bool isReady() const { return _ready; } //聊天登录成功后才可发送业务请求。
    //返回当前会话信息的副本，供资源服务和认证流程读取。
    ServerInfo session() const { return _current; }

    //把会话加入增量同步队列。当前打开的会话可以优先。
    void syncHistory(qint64 threadId, bool prioritize = false);
    //队列或在途请求还有工作时，消息搜索等界面需要保留同步提示。
    bool historySyncing() const { return _history_active.thread > 0 || !_history_queue.isEmpty(); }

signals:
    void historySyncChanged(); //历史同步开始或结束，界面据此更新状态。
    void connecting(); //开始连接，界面可显示进度
    void connectFailed(const QString &msg, int code = 0); //code=0 连接层失败，其余为服务端错误码
    void sessionReady(); //长连接就绪，可以进入聊天界面
    //普通断线后的自动重连：attempt 从 1 开始；成功后发 reconnected
    void reconnecting(int attempt);
    void reconnected(); //重连并重新登录完成，可以移除断线横条。
    //重连到上限或遇到失效凭证：不再重试，交给外壳提示重新登录
    void reconnectFailed(const QString &msg);
    //收到别人发来的新消息：外壳据此弹系统通知；title 已是会话/群名
    void messageArrived(
        const QString &title, const QString &body, qint64 threadId, int threadType, int peerUid);
    void friendApproved(int uid); //别人通过我的申请，界面只更新红点
    void friendAdded(int uid); //我自己同意别人，界面直接进入会话

private:
    SessionService(); //接入聊天网络事件，并设置连接、心跳、历史和退出定时器。

    void onTcpConnected(bool ok); //传输层连接完成后发送聊天登录帧。
    void onChatLoginFailed(int code); //根据错误是否可恢复，选择报告失败或重连。
    void onChatLoggedIn(const QJsonObject &data); //装入账号和首屏数据，启动后续分页与心跳。
    //普通断线：保留账号数据与 token，按退避间隔重建长连接。
    //permanent 为真表示凭证已失效或重试到上限，不再重连
    void scheduleReconnect(const QString &reason, bool permanent = false);
    void startReconnectAttempt(); //退避到期后启动一次重连，优先向网关更新路由。
    void connectPendingRoute(); //使用当前选定的端点连接聊天服务。
    void onSessionTimeout(); //连接或登录没在时限内完成，结束本次尝试。
    void finishLogout(); //结束登出等待，断开长连接并清理会话状态。
    //收束失败的请求与定时器，向应用外壳报告原因。
    void failAndReset(const QString &msg, int code = 0);

    //拉会话历史；lastMessageId 为 0 表示第一页，否则从这个游标往后取
    void sendNextHistoryPage();
    //应用服务端的会话摘要，判断本机消息或变更游标是否落后。
    void syncThreadSnapshot(const QJsonObject &item);
    //thread_id + time 复合游标翻页：上一页最后一条的 thread_id 与活跃时间作为下一页起点
    void loadMoreThreads(qint64 lastThreadId, qint64 lastTime);
    //会话列表全部页到齐：用差集找出服务端已经没有的群（解散/被移出）
    void finishThreadList();
    void loadFriendPage(int after); //从 UID 游标继续取页，0 开始新一轮好友同步。
    void clearFriendPages(); //丢弃未收齐的好友页，同时结束这一轮实时变更记录。
    QJsonArray _friend_snapshot; //本轮分页收集到的好友资料。
    int _friend_cursor = -1; //最近请求的起点，-1 表示没有在拉好友页。

    ServerInfo _current{}; //当前已经认证的聊天路由。
    ServerInfo _pending{}; //等待连接的会话信息
    bool _ready; //会话已认证，聊天业务可用。
    bool _connecting = false; //连接或聊天登录正在执行。
    //用户是否还想保持连接：主动退出/被踢时置 false，断线回调据此决定要不要重连
    bool _want_connection = false;
    bool _reconnecting = false; //正在恢复断线前的会话。
    int _reconnect_attempt = 0; //本轮重连已开始的次数。
    QTimer _reconnect_timer; //退避等待，触发后真正发下一次连接
    QTimer _timeout; //连接 + 登录的整体超时，避免界面无限等待
    QTimer _heartbeat; //会话建立后的保活
    //心跳看门狗：TCP 没报断开但服务端已经不可达时，靠回包超时触发重连
    QTimer _heartbeat_watchdog;
    QTimer _logout_timer; //登出回包超时：控制面不回包也不能把连接一直挂着
    bool _logging_out = false; //正在等登出回包，避免重复发帧
    //单个会话的一项同步工作，消息流和变更流分别排队。
    struct HistoryPage {
        qint64 thread = 0; //所属会话。空任务为 0。
        qint64 cursor = 0; //已处理到的消息号或变更编号。
        bool changes = false; //为真时拉已读以外的消息变更流，如撤回和资源就绪。
        bool retried = false; //本页超时后是否已补发一次。
    };
    QQueue<HistoryPage> _history_queue; //待发送的历史请求。
    HistoryPage _history_active; //唯一一页在途的历史请求。
    QTimer _history_timeout; //单页超时后推进或重试，防止队列永久卡住。
    qint64 _history_request = 0; //请求流水号，用来忽略超时后迟到的回包。
    int _sync_ticks = 0; //心跳节拍，决定何时顺带查询会话变更。
    qint64 _sync_after = 0; //下一轮会话快照的全局游标。
    bool _thread_refresh_pending = false; //正在分批拉取会话列表，避免重复启动整轮同步。
    QSet<qint64> _seen_threads; //本次登录服务端会话列表里出现过的 thread_id
    bool _threads_complete = false; //服务端会话列表已经完整，之后可以对比已离开的群。
};

#endif // SESSIONSERVICE_H
