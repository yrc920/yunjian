# 08 · StatusServer · 实例路由与会话租约

StatusServer 保存当前能接收客户端的聊天实例，负责登录令牌、租约和在线位置。它提供内部 gRPC 接口，由网关、聊天和资源服务调用。

[系统架构](01-architecture.md) · [gRPC 定义](../server/proto/message.proto) · [实例配置](../server/services/StatusServer/config.ini.example)

## 组件与状态

| 文件 | 责任 |
| --- | --- |
| [main.cpp](../server/services/StatusServer/main.cpp) | 初始化 Redis、gRPC 和进程退出顺序 |
| [StatusServiceImpl.cpp](../server/services/StatusServer/rpc/StatusServiceImpl.cpp) | RPC 入口、参数校验、选路和租约编排 |
| [InstanceRegistry.cpp](../server/services/StatusServer/registry/InstanceRegistry.cpp) | 实例白名单、注册、负载心跳、排空、选路 |
| [SessionRegistry.cpp](../server/services/StatusServer/registry/SessionRegistry.cpp) | 用 Redis 脚本分配、续租、释放、登出和查询在线位置 |
| [ChatControlClient.cpp](../server/services/StatusServer/rpc/ChatControlClient.cpp) | 异步向目标 ChatServer 发出 `KickSession` |

### 实例如何进入选路

1. ChatServer 以 `[SelfServer] Name` 调用 `RegisterInstance`。StatusServer 核对 `[chatservers] Name` 白名单，保存客户端地址、内部 RPC 地址和 `Capacity`。
2. 聊天实例周期上报连接数与已认证会话数。实例常规 TTL 为 90 秒，心跳周期为 30 秒。注册记录过期后，实例需要重新注册才会回到候选列表。
3. `GetChatServer` 跳过排空或不可用实例，比较 `sessions / capacity`。负载相同用实例名称打破平局。`Capacity` 是选路权重，`Pick` 仍会比较达到标称容量的实例。
4. 客户端得到面向自己的聊天地址和 StatusServer 配置中发布的资源地址。服务间踢线和通知用实例的内部 RPC 地址。

| 地址 | 配置含义 |
| --- | --- |
| `AdvertiseHost` 和聊天 `Port` | 桌面端应能访问的地址与端口 |
| `AdvertiseRpcHost` 和 `RPCPort` | 内部 ChatServer RPC 所用地址与端口 |
| StatusServer 的 `[ResourceServer] Host/Port` | 随网关登录或续接响应交给客户端的资源通道地址 |

## 令牌、租约与世代

| 状态 | 标识 | 用途 |
| --- | --- | --- |
| 登录令牌 | `utoken_<uid>`，7 天 | 按密码登录签发，续接核对已有令牌，聊天连接成功分配租约时续期 |
| 在线租约 | `sess_<uid>`，90 秒 | 记录 `session_id`、实例名与 `epoch`，供转发、续租和释放使用 |
| 最近世代 | `epoch_<uid>`，写入后 24 小时 | 结合 Redis 时间生成新的连接世代，避免旧连接误清理 |
| 撤销标记 | `revoked_session_<uid>`，3 分钟 | 改密或注销时定位应被关闭的旧连接 |

### 从网关签发到聊天连接接管

- **选择路由。** 网关提交 UID。密码登录请求新的令牌，续接请求携带旧令牌并走其有效性核对。这个 RPC 返回入口地址，实际在线租约在聊天 TCP 登录时建立。
- **分配租约。** `AllocateSession` 先确认令牌和实例，再由 Redis 脚本原子更新。相同 `session_id` 的重试可复用现有世代。对不同连接的分配按 UID 限流，每 10 秒窗口最多 5 次。
- **接管连接。** 新租约提交后异步踢旧实例。踢线被延迟或丢失时，旧连接的续租会看到自己已被接管。
- **续租或恢复。** `RenewSessions` 同时刷新实例负载并返回每个连接的续租结果。租约已过期时，若世代仍匹配、令牌仍存在且没有更高世代的连接，脚本可重建租约，否则返回失效。
- **释放或退出。** 普通断线匹配连接标识和世代后释放在线位置，令牌仍可用于续接。主动登出匹配后同时删除租约和令牌。

改密或注销由 GateServer 写下撤销标记并吊销令牌。`DisconnectRevokedSession` 用仍可查到的租约定位目标，同样走异步踢线。用旧连接做释放和退出时，匹配条件可以保护已经接管的新连接。

## RPC 查阅

| 类别 | RPC |
| --- | --- |
| 入口与分配 | `GetChatServer`、`AllocateSession` |
| 在线维护 | `RenewSessions`、`ReleaseSession`、`LogoutSession`、`DisconnectRevokedSession` |
| 路由查询 | `LookupRoute`、`BatchLookupRoute` |
| 实例管理 | `RegisterInstance`、`DrainInstance`、`UnregisterInstance` |

`DrainInstance` 将实例标记为排空，新的入口分配会避开它。排空状态体现在实例心跳和选路结果中，已有连接的后续处理由运行中的 ChatServer 决定。停止进程时，ChatServer 会请求注销实例并清理连接。

## 排查路由问题

- **网关成功但客户端连不上。** 核对聊天实例发布地址和资源地址，尤其区分客户端地址与内部 RPC 地址。容器内地址通常无法由宿主机之外的桌面端直接访问。
- **多个实例只有一个收到新登录。** 查看实例登记、TTL、排空状态和 `sessions/capacity`，并确认实例名与白名单匹配。
- **频繁顶替或续租失败。** 用 UID、实例名、`session_id`、`epoch` 串起网关、StatusServer 和 ChatServer 的日志，分别检查重复登录与依赖不可用。
- **Redis 重启。** 在线路由和令牌可能需要重新建立。已持久化消息仍可从 MySQL 取得，客户端能否自动恢复取决于当前令牌和缓存状态。 [数据模型](04-data-model.md)

## 验证一轮租约接管

| 步骤 | 日志和 RPC 中应看到的关联 |
| --- | --- |
| 注册两个实例 | 两个实例名及端口分别出现，心跳不断刷新已注册实例 |
| 用一个账号建立连接 A | `AllocateSession` 记录 UID、实例和世代 |
| 同账号建立连接 B | 形成更高世代，旧实例收到 `KickSession` 或旧连接在续租时被判定失效 |
| A 的断开处理到达 | `ReleaseSession` 仅接受匹配的 `session_id` 与 `epoch`，B 的路由仍有效 |
| 在 B 主动退出 | `LogoutSession` 移除当前租约和令牌，用原令牌续接会失败 |

定位跨实例消息时，先从在线路由区分连接位于哪台聊天实例，再看 ChatServer 的路由缓存与推送失败。定位旧连接残留时，优先比较两端上报的 `epoch`、连接标识和撤销原因。 [聊天联调](14-testing.md#协议集成测试)
