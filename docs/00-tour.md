# 00 · 项目导览

这篇文档回答三个问题：**服务怎么分工**、**一次请求经过哪些文件**、**出问题先看哪里**。读完可以对代码建立整体坐标，再按需进入专题文档。

## 0.1 五个服务、六个进程

```mermaid
flowchart LR
    C["客户端"] -->|"HTTP"| G["GateServer"]
    C -->|"TCP 长连接"| H["ChatServer"]
    C -->|"TCP 资源通道"| R["ResourceServer"]

    G -->|"gRPC"| V["VerifyServer"]
    G -->|"gRPC"| S["StatusServer"]

    H -->|"gRPC"| S
    H <-->|"跨实例"| H2["ChatServer 实例 2"]

    G --- DB[("MySQL")]
    G --- RD[("Redis")]
    H --- DB
    H --- RD
    R --- DB
    R --- RD
```

| 进程 | 入口 | 主要职责 | 详细文档 |
| --- | --- | --- | --- |
| GateServer | `services/GateServer/main.cpp` | HTTP、口令校验、签发路由结果 | [07](07-gate-server.md) |
| VerifyServer | `services/VerifyServer/main.cpp` | 验证码与邮件 | [10](10-verify-server.md) |
| StatusServer | `services/StatusServer/main.cpp` | 令牌、租约、实例表、踢人 | [08](08-status-server.md) |
| ChatServer | `services/ChatServer/main.cpp` | 长连接、好友、消息、群聊 | [09](09-chat-server.md) |
| ResourceServer | `services/ResourceServer/main.cpp` | 头像与聊天资源传输 | [11](11-resource-server.md) |

## 0.2 一次登录的代码路径

```mermaid
sequenceDiagram
    autonumber
    participant UI as LoginBridge
    participant Auth as AuthService
    participant Gate as GateServer
    participant Status as StatusServer
    participant Chat as ChatServer

    UI->>Auth: login(email, password)
    Auth->>Gate: POST /user_login
    Gate->>Gate: 限流计数 → PasswordPool 校验 Argon2id
    Gate->>Status: GetChatServer(uid)
    Status->>Status: 签发 utoken_<uid>、按负载选实例
    Status-->>Gate: token + host/port + 资源地址
    Gate-->>Auth: uid / token / 地址
    Auth-->>UI: loginSucceeded(ServerInfo)
    UI->>Chat: TCP 2001 uid + token
    Chat->>Chat: Redis 校验 token → UserMgr 绑定连接
    Chat->>Status: AllocateSession(uid, sid, instance)
    Status-->>Chat: epoch + lease_seconds
    Chat-->>UI: 2002 完整快照（资料 / 好友 / 申请 / 会话）
```

涉及的关键文件：

| 步骤 | 文件 |
| --- | --- |
| HTTP 路由与处理器 | `services/GateServer/http/LogicSystem.cpp` |
| 口令哈希线程池 | `services/GateServer/auth/PasswordPool.cpp` |
| 选路与签发令牌 | `services/StatusServer/rpc/StatusServiceImpl.cpp` |
| 登录、快照与租约 | `services/ChatServer/logic/LogicSystemSession.cpp` |
| 连接与帧读写 | `services/ChatServer/transport/CSession.cpp` |
| 客户端登录页 | `client/bridge/auth/loginbridge.cpp` |
| 客户端会话建立 | `client/core/service/sessionservice.cpp` |

## 0.3 一条消息的代码路径

```mermaid
sequenceDiagram
    autonumber
    participant A as 发送方客户端
    participant C1 as ChatServer 1
    participant DB as MySQL
    participant R as SessionRouter
    participant C2 as ChatServer 2
    participant B as 接收方客户端

    A->>C1: 4007 文本帧
    C1->>C1: 校验登录态、限流、字段
    C1->>DB: 批量写入 chat_message + 推进 conversation
    C1-->>A: 4008 回执（服务端 message_id 与时间）
    C1->>R: 查接收方所在实例
    alt 同实例
        C1->>B: 4009 通知
    else 跨实例
        C1->>C2: gRPC NotifyTextChatMsg
        C2->>B: 4009 通知
    end
```

要点：

- **先落库再投递**。回执不依赖对方在线；投递失败只影响"立刻看到"，历史消息仍然完整。
- **投递在独立线程**。跨实例 RPC 截止 800 ms，不会阻塞业务线程。
- **同一连接严格有序**。消息按会话哈希进入 4 个逻辑分片之一，同一分片串行处理。

## 0.4 代码地图

### 客户端

| 职责 | 目录 |
| --- | --- |
| 程序入口、QML 模块配置与打包 | `client/app/`、`client/cmake/` |
| 窗口、认证、聊天、联系人、设置 | `client/qml/app/`、`auth/`、`chat/`、`contacts/`、`settings/` |
| 跨页面组件、主题与表情配置 | `client/qml/components/`、`theme/` |
| 界面命令、列表模型、桌面集成 | `client/bridge/` |
| 会话业务与网络收发 | `client/core/service/`、`client/network/` |
| 内存状态和 SQLite | `client/core/state/`、`client/core/store/` |

登录与页面切换从 `bridge/app/` 和 `bridge/auth/` 开始。聊天动作从 `bridge/chat/` 进入，收发、历史查询与附件传输分别在 `core/service/` 中实现。界面经由 bridge 调用业务方法，列表模型从 `UserMgr` 读取状态。

### 服务端

所有服务的进程入口都在 `main.cpp`。同一模块的头文件与实现放在一起。下面的目录都以 `server/services/` 为起点。

| 服务 | 模块 |
| --- | --- |
| GateServer | `http/` 路由和连接、`auth/` 用户口令和认证数据、`rpc/` 下游调用 |
| StatusServer | `registry/` 会话租约和实例注册、`rpc/` 服务入口与踢人调用 |
| ChatServer | `transport/` 连接、`protocol/` 帧与校验、`logic/` 客户端请求、`session/` 在线状态、`rpc/` 跨实例、`storage/` 持久化与缓存 |
| ResourceServer | `transport/` 连接、`protocol/` 帧、`transfer/` 传输请求与调度、`storage/` 文件和数据库操作、`rpc/` 服务间回调 |
| VerifyServer | `VerifyServiceImpl` 处理验证码请求，`EmailSender` 发送邮件 |

共享基础设施在 `server/common/`，按配置、缓存、数据库、日志、网络、协议和工具分组。每组的头文件与实现放在一起。RPC 定义位于 `server/proto/`。长连接的编号、帧限制、消息类型和错误码在 `server/common/protocol/` 维护，前后端直接包含这些头文件。测试按服务入口验证协议行为。修改数据库结构时，同步检查两份 `backup/` 快照与相应的 DAO。

文件名优先写清职责。同一模块内的短类型和常量可以放在一起，读写方式不同或能独立测试的逻辑单独成文件。注释贴着要理解的代码，记录单位、边界、线程归属或这样写的原因。一个调用或条件变长时，按参数或条件断行。

## 0.5 日志

| 进程 | 控制台 | 文件 |
| --- | --- | --- |
| 服务端全部 | stdout | `<服务目录>/logs/<服务名>.log`，32 MB × 5 |
| 客户端 | Debug 构建默认开 | `<AppData>/YunJian/yunjian/logs/client.log`，8 MB × 4 |

服务端日志级别在各自 `config.ini` 的 `[Log]` 调整；客户端在 `client/config.ini` 的 `[Log]` 调整。排障时先调到 `debug`，复现后改回 `info`。

## 0.6 最小运行与验证

```bash
# 1. 依赖
docker run -d --name chat-mysql -p 3306:3306 -e MYSQL_ROOT_PASSWORD=123456 mysql:8
docker run -d --name chat-redis -p 6380:6379 redis:latest redis-server --requirepass 123456
docker exec -i chat-mysql mysql -uroot -p123456 -e \
  "CREATE DATABASE yunjian DEFAULT CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci"
docker exec -i chat-mysql mysql -uroot -p123456 yunjian < backup/yunjian.sql

# 2. 构建
cd server && cmake --preset macos-clang && cmake --build --preset macos-clang

# 3. 启动（每个服务一个终端，必须在各自目录）
cd build/macos-clang/bin
(cd VerifyServer && ./VerifyServer)
(cd StatusServer && ./StatusServer)
(cd ChatServer && ./ChatServer)
(cd ChatServer2 && ./ChatServer)
(cd ResourceServer && ./ResourceServer)
(cd GateServer && ./GateServer)

# 4. 验证
curl http://127.0.0.1:8080/healthz
cd ../../.. && ctest --preset macos-clang
```

客户端使用 `backup/yunjian.sql` 的演示账号登录（密码均为 `123456`）：

| 账号 | 邮箱 |
| --- | --- |
| `test1` | `123@123.com` |
| `test2` | `456@456.com` |
| `test3` | `789@789.com` |

下一步：读 [01 架构设计](01-architecture.md) 理解为什么这样分层，或直接进入 [09 ChatServer](09-chat-server.md) 看消息处理细节。
