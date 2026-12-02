#pragma once

#include "protocol/Protocol.h"

#include <QMetaType>
#include <QString>

struct ServerInfo {
    ServerInfo() = default; //跨线程投递要求默认构造与可拷贝
    QString Host; //服务器地址
    QString Port; //服务器端口
    QString Token; //用户令牌
    int Uid = 0; //用户ID
    QString ResHost; //资源服务器地址，未配置时为空
    QString ResPort; //资源服务器端口
};

Q_DECLARE_METATYPE(ServerInfo)

//Qt 客户端内部用于把 HTTP 回包交回对应的认证操作。
enum class HttpRequest {
    ID_GET_VERIFY_CODE = 1001,
    ID_REG_USER = 1002,
    ID_RESET_PWD = 1003,
    ID_LOGIN_USER = 1004,
    ID_CLOSE_ACCOUNT = 1005,
    ID_RESUME_CHAT = 1006,
};

enum Modules {
    REGISTERMOD = 0, //注册模块
    RESETMOD = 1, //重置密码模块
    LOGINMOD = 2, //登录模块
};

//客户端用来区分网络失败、响应解析失败和收到有效回包。
enum class TransportError {
    Success = 0,
    InvalidJson = 1,
    Network = 2,
};

//由入口读取配置，网络线程启动后只读。
inline QString gate_url_prefix; //含协议与主机的网关 URL，认证接口在其后拼路径。
inline bool tcp_tls_enabled = false; //聊天与资源 TCP 通道的 TLS 开关。

Q_DECLARE_METATYPE(ReqId)
