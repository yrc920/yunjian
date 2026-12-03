# 07 · GateServer · 账号接入与网关

GateServer 是桌面端的 HTTP 入口。它完成账号认证，调用内部服务安排聊天路由，并返回聊天与资源通道的连接信息。聊天连接随后由 ChatServer 管理。

[系统架构](01-architecture.md) · [完整 HTTP 字段](03-protocol.md#网关-http) · [实例配置](../server/services/GateServer/config.ini.example)

## 源码入口与依赖

| 区域 | 实现 |
| --- | --- |
| 进程入口 | [main.cpp](../server/services/GateServer/main.cpp) 初始化配置和日志，连接 MySQL、Redis，装配 TLS 并启动监听 |
| 连接与请求 | [CServer.cpp](../server/services/GateServer/http/CServer.cpp) 接入连接，[HttpConnection.cpp](../server/services/GateServer/http/HttpConnection.cpp) 处理握手、读写和截止时间 |
| 路由 | [LogicSystem.cpp](../server/services/GateServer/http/LogicSystem.cpp) 注册七条路由并完成输入校验、限流和业务编排 |
| 凭据与事务 | [PasswordHash.cpp](../server/services/GateServer/auth/PasswordHash.cpp)、[PasswordPool.cpp](../server/services/GateServer/auth/PasswordPool.cpp)、[MysqlDao.cpp](../server/services/GateServer/auth/MysqlDao.cpp) |
| 内部调用 | [StatusGrpcClient](../server/services/GateServer/rpc/StatusGrpcClient.cpp) 申请路由和通知撤销，[VerifyGrpcClient](../server/services/GateServer/rpc/VerifyGrpcClient.cpp) 请求投递验证码 |

## HTTP 工作模型

Boost.Beast 在 Asio 的事件循环中读写请求。连接完成一个响应后关闭，握手和读取受 15 秒请求截止时间约束。路由可以立即应答，也可以推迟应答，把需要等待的工作放到线程池。

密码哈希、数据库写入、登录选路和部分账号编排运行在口令任务池，验证码 RPC 使用单独的邮件任务池。任务完成后把应答投递回该连接的执行器。队列满时返回业务码 `1101`，客户端可据此提示稍后重试。健康检查及请求入口的部分 Redis 操作直接执行，排查网关延迟时也要看依赖的连接和响应。

| 请求 | 执行路径 | 成功结果 |
| --- | --- | --- |
| `GET /healthz` | 探测 MySQL、Redis | 返回依赖连通性和进程运行时长 |
| `POST /get_verifycode` | 邮箱规范化、频控、VerifyServer RPC | 请求投递验证码 |
| `POST /user_register` | 校验字段和双密码、消费验证码、写入账号 | 新账号 UID |
| `POST /user_login` | 校验凭据、确认凭据仍有效、请求 StatusServer | UID、令牌和两条 TCP 通道的地址 |
| `POST /resume_chat` | 用 UID 与令牌请求 StatusServer 重新选路 | 当前可达的聊天、资源地址 |
| `POST /reset_pwd` | 校验验证码和账号、更新密码、撤销登录状态 | 改密结果和账号信息 |
| `POST /close_account` | 校验密码与令牌、检查群主身份、更新账号关联 | 返回注销结果。仍是群主时给出名下群列表 |

## 登录与续接

1. 邮箱统一去除首尾空白并转小写。请求先检查字段，读取当前分钟窗口内的登录失败计数，再提交密码任务。
2. `CheckPwd` 读取账号和 Argon2id 哈希并校验。凭据不匹配计入失败限流，数据库异常走服务错误处理。
3. 在请求 StatusServer 签发令牌前，`WithCurrentCredential` 核对账号仍可用且校验时的凭据仍有效，以覆盖登录和改密、注销重叠的情况。
4. 成功结果包含 `uid`、`token`、`host`、`port`、`res_host`、`res_port`。客户端再通过 `2001` 聊天登录帧申请在线租约。
5. 自动登录和断线续接用 `/resume_chat` 重新选路。令牌由 StatusServer 核对，成功建立聊天连接时再续期。

## 验证码与限流

| 约束 | 网关行为 |
| --- | --- |
| 同邮箱冷却 60 秒 | 用 Redis 的原子写入和 TTL 占用发码窗口 |
| 邮箱每小时 5 次，来源 IP 每小时 20 次 | 计数绑定到小时窗口，返回 `1022` 时提示频率限制 |
| 登录失败每分钟每账号 5 次、每 IP 20 次 | 使用分钟窗口，达到阈值返回 `1105` |
| 验证码连续错误 5 次 | Redis 脚本清除验证码，返回 `1105` |
| 验证码成功消费 | Redis 在一次脚本调用内读取、比较与删除，避免两个请求重复消费 |

IP 取自当前 TCP 连接的对端。将网关置于反向代理之后时，应考虑多个客户端共用代理来源地址会影响 IP 配额。

验证码在 VerifyServer 生成、写缓存并投递。注册先消费验证码，再写账号。改密先校验验证码，进入账号写入流程后再消费并撤销访问权。各步骤的业务错误由 HTTP 的 JSON 响应返回。 [邮件验证服务](10-verify-server.md)

## 改密与账号注销

| 操作 | 数据变化 | 会话动作 |
| --- | --- | --- |
| 改密 | 写入新的密码哈希，保留账号 UID 与关系 | 删除令牌，记录待撤销连接，通知 StatusServer 踢出该连接 |
| 注销 | 将账号改为注销状态，清除凭据与资料、好友和申请，移除活跃群中的成员身份 | 删除令牌并使公开资料缓存失效，再通知 StatusServer |
| 群主申请注销 | 查询名下活跃群，返回 `1019` 及 `groups` | 先转让或解散相关群聊，再重新申请 |

MySQL 和 Redis 分别承担持久账号数据与在线凭据状态。账号写入事务会检查 Redis 撤销步骤是否成功。两种存储各自提交，故障排查时应分别确认数据库结果、令牌是否撤销，以及下线通知是否送达。

## 配置和排查

- `[GateServer]` 配置监听端口和可选的证书。示例为本机 8080，Docker 的 TLS 示例为 8843。
- `[Password] Threads`、`QueueLimit` 控制口令任务并行和排队。并行增加会增加 Argon2id 同时占用的内存。
- `/healthz` 报告 MySQL 和 Redis 的连通性。登录后无法进入聊天时继续检查 StatusServer 到 ChatServer 的选路。接口业务失败使用 JSON `error`，探活依赖异常使用 HTTP 503。
- 修改认证入口时，需同时核对桌面端的 [AuthService](../client/core/service/authservice.cpp)、现有 [协议测试客户端](../server/tests/integration/TestClient.cpp) 和服务端限流路径。
