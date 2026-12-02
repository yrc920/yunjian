# 10 · VerifyServer · 邮件验证码

VerifyServer 提供内部 gRPC 方法 `VerifyService.GetVerifyCode`。它生成或读取该邮箱尚在有效期内的验证码，并通过 SMTP over TLS 投递。HTTP 入口、请求频率和使用验证码的业务逻辑由 GateServer 负责。

[网关频控与消费流程](07-gate-server.md#验证码与限流) · [配置示例](../server/services/VerifyServer/config.ini.example)

## 进程与依赖

| 组件 | 职责 |
| --- | --- |
| [main.cpp](../server/services/VerifyServer/main.cpp) | 初始化日志、Redis 和 Poco SSL，注册 gRPC 服务，处理退出 |
| [VerifyServiceImpl.cpp](../server/services/VerifyServer/VerifyServiceImpl.cpp) | 生成验证码、读写 Redis、组织邮件内容、返回业务结果 |
| [EmailSender.cpp](../server/services/VerifyServer/EmailSender.cpp) | 构造 TLS 连接，校验 SMTP 服务器，认证并发送邮件 |
| [message.proto](../server/proto/message.proto) | 声明 `GetVerifyReq` 与 `GetVerifyRsp` |

## 一封验证码邮件的生命周期

1. 桌面端请求网关的 `/get_verifycode`。GateServer 规范化邮箱，检查冷却与发码配额，再用邮件任务池发出截止时间为 8 秒的 gRPC 调用。
2. VerifyServer 查 Redis 的 `code_<email>`。读取已有可用值时沿用同一验证码，保持其原始过期时间。没有读到值时生成 4 位数字，用 `SETEX` 保存 600 秒。
3. 验证码写入成功后，经 SMTP 发送 UTF-8 文本邮件。SMTP 返回失败时，应答业务码 `1023`，已写入的验证码由原 TTL 管理。
4. 之后用户把验证码提交给注册或改密接口。GateServer 用同一个邮箱键校验，并在业务规定的消费点原子删除。连续错误达 5 次时，网关也会让当前验证码失效。

成功和失败响应都会回填 `email`，以 `error` 表达业务状态。验证码只写入 Redis 和邮件正文，gRPC 应答没有验证码字段。

## SMTP 参数

| `[Email]` 键 | 用途 |
| --- | --- |
| `Host`、`Port` | SMTP 主机和隐式 TLS 端口，示例端口为 465 |
| `User`、`Pass` | 发件账号和其 SMTP 密码或授权码 |
| `From` | 邮件发件人，空值时使用 `User` |
| `CA` | 可选 CA 证书包。未配置时尝试常见系统证书包和 OpenSSL 默认信任库 |

SMTP 先建立 TLS 连接，启用证书与主机名校验，再通过 `AUTH_LOGIN` 认证。外部网络、防火墙、主机名和信任库都会影响邮件投递。容器配置通过 `EMAIL_*` 注入。 [配置参考](05-configuration.md#docker-环境)

## 故障与测试

| 结果 | 如何检查 |
| --- | --- |
| `1022` | 查 GateServer 的冷却、邮箱配额和来源 IP 配额 |
| `1023` | 查 VerifyServer 邮件日志中的 TLS、认证和 SMTP 响应 |
| `1002` | 查 Redis 连接、验证码写入与网关到 VerifyServer 的 RPC |
| `1003` / `1004` | 发生在网关消费阶段，核对邮箱、验证码有效期和输错次数 |

验证 SMTP 时使用专用邮箱，分别观察网关应答、VerifyServer 处理结果和收件情况。测试改密时可用隔离缓存及一次性账号走服务端的可选测试分支，相关环境变量见 [测试与验收](14-testing.md#协议集成测试)。
