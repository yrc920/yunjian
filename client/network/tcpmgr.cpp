#include "protocol/Protocol.h"
#include "tcpmgr.h"

#include "core/log.h"
#include "core/state/chatdata.h"
#include "core/state/userdata.h"
#include "core/state/usermgr.h"
#include "network/types.h"

#include <memory>
#include <QAbstractSocket>
#include <QByteArray>
#include <QDebug>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QLoggingCategory>
#include <QObject>
#include <QSslError>
#include <QString>
#include <QThread>

//聊天连接循环读取固定长度的头和包体。同一读回调可能收到多帧，也可能只收到半帧。

namespace {
//帧体不是合法 JSON：协议层异常，带上消息号便于与服务端日志对照
void LogBadBody(ReqId id)
{
    qCWarning(lcNet, "msg %d: body is not a json object", static_cast<int>(id));
}

//3007 和 3008 的备注与标签都是接收者给好友设置的值。
void ReadFriendSettings(const QJsonObject &data, AuthRsp &approval)
{
    approval._back = data.value("back").toString();
    const auto tags = data.value("tags").toArray();
    for (const auto &item : tags) {
        const QString tag = item.toString();
        if (!tag.isEmpty() && !approval._tags.contains(tag))
            approval._tags.append(tag);
    }
}
}

TcpMgr::TcpMgr() : _host(""), _port(0), _b_recv_pending(false), _message_id(0), _message_len(0)
{
    registerMetaType();

    //传输层就绪：明文是 connected，TLS 要等握手完成（encrypted）才算真的连上
    auto on_transport_ready = [this]() {
        qCInfo(lcNet, "chat channel connected");
        _manual_close = false;
        emit sig_con_success(true);
    };
    QObject::connect(&_socket, &QTcpSocket::connected, this, [this, on_transport_ready]() {
        if (tcp_tls_enabled)
            return; //握手在 connected 之后，交给 encrypted 通知
        on_transport_ready();
    });
    QObject::connect(&_socket, &QSslSocket::encrypted, this, on_transport_ready);
    //证书不受信、域名不匹配都会走到这里；QSslSocket 默认在信号之后断开连接
    QObject::connect(
        &_socket, &QSslSocket::sslErrors, this, [this](const QList<QSslError> &errors) {
            const QString reason = errors.isEmpty() ? QStringLiteral("TLS handshake failed")
                                                    : errors.first().errorString();
            qCWarning(lcNet) << "[tcp] tls error:" << reason;
            emit sig_con_failed(reason);
        });

    //连接错误交给会话层处理，正常断开由断连信号处理。
    QObject::connect(
        &_socket, &QAbstractSocket::errorOccurred, this, [this](QAbstractSocket::SocketError err) {
            if (err == QAbstractSocket::RemoteHostClosedError)
                return; //对端正常断开由 sig_connection_closed 处理
            qCWarning(lcNet) << "[tcp] connect error:" << err << _socket.errorString();
            emit sig_con_failed(_socket.errorString());
        });

    //有新字节可读时进入回调，缓冲中可能还留着上一段半包。
    QObject::connect(&_socket, &QTcpSocket::readyRead, this, [this]() {
        _buffer.append(_socket.readAll());

        forever {
            if (!_b_recv_pending) {
                if (_buffer.size() < wire::chatHeaderBytes)
                    return; //包头未满，等待下一次 readyRead

                //每次从当前缓冲区的首字节读头，QDataStream 的读取位置不会随缓冲区重置。
                QDataStream stream(_buffer.left(wire::chatHeaderBytes));
                stream.setByteOrder(QDataStream::BigEndian);
                stream >> _message_id >> _message_len;
                _buffer.remove(0, wire::chatHeaderBytes);

                //无法确定下一帧边界，交给会话层重新接入。
                if (_message_len == 0 || _message_len > wire::chatResponseBytes) {
                    qCWarning(lcNet) << "[tcp] invalid frame length" << _message_len;
                    resetRecvState();
                    _socket.abort(); //disconnected 会走统一清理并通知会话层
                    return;
                }
            }

            if (_buffer.size() < _message_len) {
                _b_recv_pending = true; //保留已经解析的头，下次直接等包体
                return;
            }

            _b_recv_pending = false;
            const QByteArray messageBody = _buffer.left(_message_len);
            _buffer.remove(0, _message_len); //其余字节可能是下一帧
            handleMsg(ReqId(_message_id), _message_len, messageBody);
        }
    });

    QObject::connect(&_socket, &QTcpSocket::disconnected, this, [this]() {
        qCInfo(lcNet, "chat channel disconnected");
        //收发缓冲属于断开的连接，重连时从空状态开始。
        resetRecvState();
        _send_queue.clear();
        _current_block.clear();
        _bytes_sent = 0;
        _pending = false;

        if (_manual_close) {
            _manual_close = false;
            return;
        }
        emit sig_connection_closed();
    });

    QObject::connect(this, &TcpMgr::sig_send_data, this, &TcpMgr::slot_send_data);
    //连接请求与关闭请求也交给本对象所在线程执行
    QObject::connect(this, &TcpMgr::sig_connect_tcp, this, &TcpMgr::slot_tcp_connect);
    QObject::connect(this, &TcpMgr::sig_close_connection, this, &TcpMgr::CloseConnection);

    //按 bytesWritten 推进当前帧，帧写完后才取下一项。
    QObject::connect(&_socket, &QTcpSocket::bytesWritten, this, [this](qint64 bytes) {
        _bytes_sent += bytes;
        if (_bytes_sent < _current_block.size()) {
            _socket.write(_current_block.mid(_bytes_sent));
            return;
        }

        if (_send_queue.isEmpty()) {
            _current_block.clear();
            _bytes_sent = 0;
            _pending = false;
            return;
        }

        _current_block = _send_queue.dequeue();
        _bytes_sent = 0;
        _pending = true;
        _socket.write(_current_block);
    });

    initHandlers();
}

void TcpMgr::registerMetaType()
{
    //跨线程队列连接需要运行时打包/解包参数，自定义类型必须注册
    qRegisterMetaType<ServerInfo>("ServerInfo");
    qRegisterMetaType<ReqId>("ReqId");
    qRegisterMetaType<std::shared_ptr<SearchInfo>>("std::shared_ptr<SearchInfo>");
    qRegisterMetaType<std::shared_ptr<AddFriendApply>>("std::shared_ptr<AddFriendApply>");
    qRegisterMetaType<std::shared_ptr<AuthRsp>>("std::shared_ptr<AuthRsp>");
    qRegisterMetaType<std::shared_ptr<TextChatMsg>>("std::shared_ptr<TextChatMsg>");
}

void TcpMgr::MoveToThread(QThread *thread)
{
    if (!thread)
        return;
    //成员 socket 没有设置 QObject 父对象，需要单独移到网络线程。
    moveToThread(thread);
    _socket.moveToThread(thread);
}

void TcpMgr::ConnectToServer(const ServerInfo &info)
{
    emit sig_connect_tcp(info); //将当前的聊天端点和凭据排队交给网络线程。
}

void TcpMgr::CloseConnectionAsync()
{
    emit sig_close_connection(); //关闭动作在聊天网络线程上执行，调用方不用直接动套接字。
}

void TcpMgr::resetRecvState()
{
    _buffer.clear(); //半包数据属于上一条流，不能带到下一次解析
    _b_recv_pending = false; //回到等待4字节头部的状态
    _message_id = 0; //清掉当前帧的编号。
    _message_len = 0; //清掉当前包长，下一帧须重新读头。
}

void TcpMgr::CloseConnection()
{
    _manual_close = true;
    _socket.abort(); //立即结束当前连接。
    resetRecvState();
    _send_queue.clear(); //清空发送队列。
    _current_block.clear(); //释放已经发送完或不能再发送的帧。
    _bytes_sent = 0; //下一帧从第一个字节开始写。
    _pending = false; //本轮写入结束。下一个待发帧可以重新启动写入。
}

TcpMgr::~TcpMgr()
{
}

void TcpMgr::initHandlers()
{
    //shared_from_this()只能在对象已经完全构建之后调用
    //auto self = shared_from_this();

    //注册处理登录响应的消息处理函数
    _handlers.insert(ID_CHAT_LOGIN_RSP, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(len); //表示这个参数在函数体内未使用，避免编译器警告

        QJsonDocument jsonDoc = QJsonDocument::fromJson(data);

        if (jsonDoc.isNull()) {
            LogBadBody(id);
            return;
        }

        QJsonObject jsonObj = jsonDoc.object(); //从QJsonDocument中提取QJsonObject

        //如果JSON对象中不包含"error"字段，说明服务器返回的数据格式不正确
        if (!jsonObj.contains("error")) {
            qCWarning(lcNet, "login rsp without error field");
            emit sig_login_failed(
                static_cast<int>(TransportError::InvalidJson)); //回包不完整按协议错误处理
            return;
        }

        int err = jsonObj["error"].toInt();
        //如果服务器返回的错误码不为0，说明登录失败
        if (err != ErrorCodes::Success) {
            qCWarning(lcNet, "login failed, error=%d", err);
            emit sig_login_failed(err); //发出登录失败的信号，参数为错误码
            return;
        }

        emit sig_login_success(jsonObj);
    });

    auto emitJson = [this](ReqId expected, auto signal) {
        //登记到处理函数表。
        _handlers.insert(expected, [this, signal](ReqId id, int len, QByteArray data) {
            Q_UNUSED(id);
            Q_UNUSED(len);
            const auto document = QJsonDocument::fromJson(data);
            if (!document.isObject())
                return;
            const auto object = document.object();
            if (object.value("error").toInt() == ErrorCodes::Success)
                emit(this->*signal)(object);
        });
    };
    //注册好友列表回包的接收处理。
    _handlers.insert(ID_LIST_FRIENDS_RSP, [this](ReqId, int, QByteArray bytes) {
        emit sig_friend_page(QJsonDocument::fromJson(bytes).object());
    });
    //注册会话列表回包的接收处理。
    _handlers.insert(ID_LOAD_CHAT_THREAD_RSP, [this](ReqId, int, QByteArray bytes) {
        emit sig_chat_threads(QJsonDocument::fromJson(bytes).object());
    });
    //注册历史消息回包的接收处理。
    _handlers.insert(ID_LOAD_CHAT_MSG_RSP, [this](ReqId, int, QByteArray bytes) {
        const auto document = QJsonDocument::fromJson(bytes);
        emit sig_chat_messages(document.object());
    });
    //图片回执成功失败都要回传：成功后启动资源上传，失败要把消息标成发送失败
    _handlers.insert(ID_IMG_CHAT_MSG_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_chat_img_rsp(document.object());
    });
    //图片已上传完成的推送：插入接收方消息，本地没有压缩图时再发起下载
    _handlers.insert(ID_NOTIFY_IMG_CHAT_MSG_REQ, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_image_notify(document.object());
    });
    //视频/文件回执与上传完成通知：成功后才上传资源，通知只建卡片不自动下载
    emitJson(ID_RESOURCE_CHAT_MSG_RSP, &TcpMgr::sig_resource_chat_rsp);
    emitJson(ID_NOTIFY_RESOURCE_CHAT_MSG_REQ, &TcpMgr::sig_resource_notify);
    //创建会话失败也要回传，客户端据此清除 pending 并允许重试
    _handlers.insert(ID_CREATE_PRIVATE_CHAT_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_private_chat_created(document.object());
    });

    //资料与备注修改：成功失败都要交给业务层，界面要按 error 给出提示
    _handlers.insert(ID_UPDATE_PROFILE_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_profile_updated(document.object());
    });
    //注册修改好友备注回包的接收处理。
    _handlers.insert(ID_UPDATE_FRIEND_REMARK_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_friend_remark_updated(document.object());
    });
    //按 uid 拉最新资料：昵称与签名随时会变，打开会话或资料页时刷新一次
    _handlers.insert(ID_GET_PROFILE_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_profile_loaded(document.object());
    });
    //好友资料变更推送：昵称、签名或头像改了，在线好友立即覆盖本地缓存
    _handlers.insert(ID_NOTIFY_PROFILE_CHANGED, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_friend_profile_changed(document.object());
    });
    //已读上报回包：只是确认，客户端不需要额外动作
    _handlers.insert(ID_MARK_READ_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_mark_read_rsp(document.object());
    });
    //对端已读：把这条会话里自己发的、消息号不超过它的消息标成已读
    _handlers.insert(ID_NOTIFY_MSG_READ, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_message_read(document.object());
    });
    //撤回回包：成功后本端也要把气泡换成提示
    _handlers.insert(ID_RECALL_MSG_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_recall_rsp(document.object());
    });
    //登记到处理函数表。
    _handlers.insert(ID_NOTIFY_MSG_RECALLED, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_message_recalled(document.object());
    });
    //删好友回包：失败也交给业务层，界面要给出原因
    _handlers.insert(ID_DELETE_FRIEND_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_delete_friend_rsp(document.object());
    });

    //群聊回包：失败要带原因，不能用只转发成功结果的辅助函数
    _handlers.insert(ID_CREATE_GROUP_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_group_created(document.object());
    });
    //注册群资料查询回包的接收处理。
    _handlers.insert(ID_GET_GROUP_INFO_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_group_info(document.object());
    });
    //注册修改群资料回包的接收处理。
    _handlers.insert(ID_UPDATE_GROUP_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_group_updated(document.object());
    });
    //注册群成员操作回包的接收处理。
    _handlers.insert(ID_GROUP_MEMBER_OP_RSP, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_group_member_op(document.object());
    });
    //群资料/成员/被移出/解散的推送：所有在线成员都会收到同一份 JSON
    _handlers.insert(ID_NOTIFY_GROUP_CHANGED, [this](ReqId, int, QByteArray data) {
        const auto document = QJsonDocument::fromJson(data);
        if (document.isObject())
            emit sig_group_changed(document.object());
    });

    //注册处理用户搜索响应的消息处理函数
    _handlers.insert(ID_SEARCH_USER_RSP, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(len); //表示这个参数在函数体内未使用，避免编译器警告

        QJsonDocument jsonDoc = QJsonDocument::fromJson(data);

        if (jsonDoc.isNull()) {
            LogBadBody(id);
            return;
        }

        QJsonObject jsonObj = jsonDoc.object(); //从QJsonDocument中提取QJsonObject

        //如果JSON对象中不包含"error"字段，说明服务器返回的数据格式不正确
        if (!jsonObj.contains("error")) {
            qCWarning(lcNet, "search rsp without error field");
            emit sig_user_search(nullptr); //发出用户搜索结果的信号，参数为nullptr表示搜索失败
            return;
        }

        int err = jsonObj["error"].toInt();
        //如果服务器返回的错误码不为0，说明登录失败
        if (err != ErrorCodes::Success) {
            qCWarning(lcNet, "search failed, error=%d", err);
            emit sig_user_search(nullptr); //发出用户搜索结果的信号，参数为nullptr表示搜索失败
            return;
        }

        //从JSON对象中提取用户信息并创建一个SearchInfo对象的智能指针
        //搜索关系由服务端依据双方的好友关系和待处理申请计算。
        auto search_info = std::make_shared<SearchInfo>(jsonObj["uid"].toInt(),
            jsonObj["name"].toString(), jsonObj["nick"].toString(), jsonObj["desc"].toString(),
            jsonObj["sex"].toInt(), jsonObj["icon"].toString(),
            jsonObj.contains("relation") ? jsonObj["relation"].toInt() : -1);

        emit sig_user_search(search_info); //发出用户搜索结果的信号
    });

    //注册处理添加好友响应的消息处理函数
    //失败回包同样要交给上层，界面才能提示“申请没有发出去”
    _handlers.insert(ID_ADD_FRIEND_RSP, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(len);

        const QJsonDocument jsonDoc = QJsonDocument::fromJson(data);
        if (!jsonDoc.isObject()) {
            qCWarning(lcNet, "add-friend rsp without error field");
            emit sig_add_friend_rsp(QJsonObject{
                {QStringLiteral("error"), static_cast<int>(TransportError::InvalidJson)}});
            return;
        }
        emit sig_add_friend_rsp(jsonDoc.object());
    });

    //注册处理添加好友申请通知的消息处理函数
    _handlers.insert(ID_NOTIFY_ADD_FRIEND_REQ, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(len); //表示这个参数在函数体内未使用，避免编译器警告

        QJsonDocument jsonDoc = QJsonDocument::fromJson(data);

        if (jsonDoc.isNull()) {
            LogBadBody(id);
            return;
        }

        QJsonObject jsonObj = jsonDoc.object(); //从QJsonDocument中提取QJsonObject

        //如果JSON对象中不包含"error"字段，说明服务器返回的数据格式不正确
        if (!jsonObj.contains("error")) {
            qCWarning(lcNet, "add-friend notify without error field");
            return;
        }

        int err = jsonObj["error"].toInt();
        //如果服务器返回的错误码不为0，说明添加好友申请通知失败
        if (err != ErrorCodes::Success) {
            qCWarning(lcNet, "add-friend notify error=%d", err);
            return;
        }

        //从JSON对象中提取好友申请信息并创建一个AddFriendApply对象的智能指针
        int from_uid = jsonObj["applyuid"].toInt();
        QString name = jsonObj["name"].toString();
        QString desc = jsonObj["desc"].toString();
        QString icon = jsonObj["icon"].toString();
        QString nick = jsonObj["nick"].toString();
        int sex = jsonObj["sex"].toInt(); //取出本次处理用的资料中的性别值。
        auto apply_info = std::make_shared<AddFriendApply>(from_uid, name, desc, icon, nick, sex);

        emit sig_friend_apply(apply_info); //发出好友申请通知的信号
    });

    //注册处理好友申请认证通知的消息处理函数(申请人同意了我的好友申请))
    _handlers.insert(ID_NOTIFY_AUTH_FRIEND_REQ, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(len);
        QJsonDocument jsonDoc = QJsonDocument::fromJson(data);

        if (jsonDoc.isNull()) {
            LogBadBody(id);
            return;
        }

        QJsonObject jsonObj = jsonDoc.object();
        if (!jsonObj.contains("error")) {
            qCWarning(lcNet, "auth-friend notify without error field");
            return;
        }

        int err = jsonObj["error"].toInt();
        if (err != ErrorCodes::Success) {
            qCWarning(lcNet, "auth-friend notify error=%d", err);
            return;
        }

        int from_uid = jsonObj["fromuid"].toInt();
        QString name = jsonObj["name"].toString();
        QString nick = jsonObj["nick"].toString();
        QString icon = jsonObj["icon"].toString();
        int sex = jsonObj["sex"].toInt(); //取出本次处理用的资料中的性别值。

        //3008 是"对方通过我的申请"：用 AuthRsp 交给会话层，走和 3007 同一套装配，
        //否则通过语不会计未读、顶部关系提示也不会清
        auto auth_info = std::make_shared<AuthRsp>(
            from_uid, name, nick, icon, sex, jsonObj["thread_id"].toVariant().toLongLong());
        ReadFriendSettings(jsonObj, *auth_info);
        for (const auto &value : jsonObj["welcome_msgs"].toArray()) {
            const auto item = value.toObject();
            auto welcome = std::make_shared<TextChatData>(item["msgid"].toString(),
                item["content"].toString(), item["fromuid"].toInt(from_uid),
                item["touid"].toInt(UserMgr::GetInstance()->GetUid()),
                item["message_id"].toVariant().toLongLong(),
                jsonObj["thread_id"].toVariant().toLongLong(),
                static_cast<ChatMessageStatus>(item["status"].toInt(3)));
            //欢迎消息也带落库时间：加好友那一刻就是它们的时间，聊天里正常显示时间条
            welcome->_time = item["time"].toVariant().toLongLong();
            auth_info->_welcome_msgs.push_back(welcome);
        }

        emit sig_auth_rsp(auth_info);
    });

    //注册处理好友申请认证通知的消息处理函数(我同意了对方的好友申请，对方收到通知)
    _handlers.insert(ID_AUTH_FRIEND_RSP, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(len);
        QJsonDocument jsonDoc = QJsonDocument::fromJson(data);

        if (jsonDoc.isNull()) {
            LogBadBody(id);
            return;
        }

        QJsonObject jsonObj = jsonDoc.object();

        if (!jsonObj.contains("error")) {
            qCWarning(lcNet, "auth-friend without error field");
            return;
        }

        int err = jsonObj["error"].toInt();
        if (err != ErrorCodes::Success) {
            qCWarning(lcNet, "auth-friend failed, error=%d", err);
            return;
        }

        auto name = jsonObj["name"].toString();
        auto nick = jsonObj["nick"].toString();
        auto icon = jsonObj["icon"].toString();
        auto sex = jsonObj["sex"].toInt(); //取出本次处理用的资料中的性别值。
        auto uid = jsonObj["uid"].toInt();
        auto rsp = std::make_shared<AuthRsp>(
            uid, name, nick, icon, sex, jsonObj["thread_id"].toVariant().toLongLong());
        ReadFriendSettings(jsonObj, *rsp);
        for (const auto &value : jsonObj["welcome_msgs"].toArray()) {
            const auto item = value.toObject();
            auto welcome = std::make_shared<TextChatData>(item["msgid"].toString(),
                item["content"].toString(), item["fromuid"].toInt(uid),
                item["touid"].toInt(UserMgr::GetInstance()->GetUid()),
                item["message_id"].toVariant().toLongLong(),
                jsonObj["thread_id"].toVariant().toLongLong(),
                static_cast<ChatMessageStatus>(item["status"].toInt(1)));
            //欢迎消息也带落库时间：加好友那一刻就是它们的时间，聊天里正常显示时间条
            welcome->_time = item["time"].toVariant().toLongLong();
            rsp->_welcome_msgs.push_back(welcome);
        }
        emit sig_auth_friend_rsp(rsp);
    });

    //注册文本消息回包的接收处理。
    _handlers.insert(ID_TEXT_CHAT_MSG_RSP, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(len);
        QJsonDocument jsonDoc = QJsonDocument::fromJson(data);

        if (jsonDoc.isNull()) {
            LogBadBody(id);
            return;
        }

        QJsonObject jsonObj = jsonDoc.object();

        if (!jsonObj.contains("error")) {
            //缺 error 字段说明服务端回包不完整：按协议错误处理并通知上层，
            //否则这条消息的气泡会一直停在"发送中"
            qCWarning(lcNet, "send-msg rsp without error field");
            QJsonObject failed = jsonObj;
            failed.insert(QStringLiteral("error"), static_cast<int>(TransportError::InvalidJson));
            emit sig_chat_msg_failed(failed);
            return;
        }

        int err = jsonObj["error"].toInt();
        if (err != ErrorCodes::Success) {
            qCWarning(lcNet, "send-msg failed, error=%d", err);
            emit sig_chat_msg_failed(jsonObj);
            return;
        }

        const auto message = std::make_shared<TextChatMsg>(jsonObj["fromuid"].toInt(),
            jsonObj["touid"].toInt(), jsonObj["text_array"].toArray(),
            jsonObj["thread_id"].toVariant().toLongLong(), jsonObj.value("thread_type").toInt(1));
        emit sig_text_chat_msg(message);
    });

    //注册文本消息的接收处理。
    _handlers.insert(ID_NOTIFY_TEXT_CHAT_MSG_REQ, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(len);
        QJsonDocument jsonDoc = QJsonDocument::fromJson(data);

        if (jsonDoc.isNull()) {
            LogBadBody(id);
            return;
        }

        QJsonObject jsonObj = jsonDoc.object();

        if (!jsonObj.contains("error")) {
            qCWarning(lcNet, "msg notify without error field");
            return;
        }

        int err = jsonObj["error"].toInt();
        if (err != ErrorCodes::Success) {
            qCWarning(lcNet, "msg notify error=%d", err);
            return;
        }

        auto msg_ptr = std::make_shared<TextChatMsg>(jsonObj["fromuid"].toInt(),
            jsonObj["touid"].toInt(), jsonObj["text_array"].toArray(),
            jsonObj["thread_id"].toVariant().toLongLong(), jsonObj.value("thread_type").toInt(1));
        emit sig_text_chat_msg(msg_ptr);
    });

    //登记到处理函数表。
    _handlers.insert(ID_NOTIFY_OFF_LINE_REQ, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(len);
        QJsonDocument jsonDoc = QJsonDocument::fromJson(data);

        if (jsonDoc.isNull()) {
            LogBadBody(id);
            return;
        }

        QJsonObject jsonObj = jsonDoc.object();

        if (!jsonObj.contains("error")) {
            qCWarning(lcNet, "offline notify without error field");
            return;
        }

        int err = jsonObj["error"].toInt();
        if (err != ErrorCodes::Success) {
            qCWarning(lcNet, "offline notify error=%d", err);
            return;
        }

        auto uid = jsonObj["uid"].toInt();
        const int reason = jsonObj.value("reason").toInt(1);
        qCInfo(lcNet, "kicked by new login, uid=%d reason=%d", uid, reason);
        //断开连接并通知界面；异地登录必须由界面提示用户，不能静默重连把新会话顶掉
        emit sig_notify_offline(reason);
    });

    //注册主动登出回包的接收处理。
    _handlers.insert(ID_LOGOUT_RSP, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(id);
        Q_UNUSED(len);
        Q_UNUSED(data);
        emit sig_logout_rsp(); //收到回包只通知会话层收尾，界面已经回到登录页
    });

    //登记到处理函数表。
    _handlers.insert(ID_HEARTBEAT_RSP, [this](ReqId id, int len, QByteArray data) {
        Q_UNUSED(len);
        QJsonDocument jsonDoc = QJsonDocument::fromJson(data);

        if (jsonDoc.isNull()) {
            LogBadBody(id);
            return;
        }

        QJsonObject jsonObj = jsonDoc.object();

        if (!jsonObj.contains("error")) {
            qCWarning(lcNet, "heartbeat rsp without error field");
            return;
        }

        int err = jsonObj["error"].toInt();
        if (err != ErrorCodes::Success) {
            qCWarning(lcNet, "heartbeat error=%d", err);
            return;
        }

        emit sig_heartbeat_ok(jsonObj);
    });
}

void TcpMgr::handleMsg(ReqId id, int len, QByteArray data)
{
    auto find_iter = _handlers.find(id); //在_handlers中查找对应消息ID的处理函数
    //如果没有找到对应的处理函数，输出调试信息并返回
    if (find_iter == _handlers.end()) {
        qCWarning(lcNet, "no handler for msg %d", static_cast<int>(id));
        return;
    }

    find_iter.value()(id, len, data); //调用找到的处理函数，传入消息ID、消息长度和消息数据
}

void TcpMgr::slot_tcp_connect(ServerInfo info)
{
    qCDebug(lcNet, "tcp connect requested");
    _host = info.Host; //服务器地址
    _port = static_cast<uint16_t>(info.Port.toUInt()); //服务器端口
    CloseConnection();
    if (tcp_tls_enabled)
        _socket.connectToHostEncrypted(_host, _port); //加密连接：握手完成后才发 encrypted
    else
        _socket.connectToHost(_host, _port); //连接到服务器(异步)
}

//按聊天协议写入消息号和包体长度，再由同一个套接字按队列顺序发送。
void TcpMgr::slot_send_data(ReqId reqId, QByteArray dataBytes)
{
    if (_socket.state() != QAbstractSocket::ConnectedState ||
        dataBytes.size() > wire::chatRequestBytes) {
        qCWarning(lcNet) << "Cannot send frame: disconnected or payload exceeds"
                         << wire::chatRequestBytes << "bytes";
        return;
    }

    uint16_t id = reqId; //将ReqId转换为uint16_t类型的消息ID
    quint16 len = static_cast<quint16>(dataBytes.size()); //计算长度(使用网络字节序转换)

    QByteArray block; //创建一个QByteArray用于存储要发送的所有数据
    QDataStream out(&block, QIODevice::WriteOnly);

    out.setByteOrder(QDataStream::BigEndian); //设置数据流使用网络字节序
    out << id << len; //写入ID和长度
    block.append(dataBytes); //添加字符串数据

    //已有数据在发送时先入队，等bytesWritten把当前块发完再取
    if (_pending) {
        _send_queue.enqueue(block); //排入发送队列。
        return;
    }

    _current_block = block;
    _bytes_sent = 0; //下一帧从第一个字节开始写。
    _pending = true; //记录当前已有写入，避免再次从同一位置发送。
    _socket.write(_current_block);
}
