# 05 · 配置参考

macOS 桌面端的 `config.ini` 位于应用包的 `Contents/Resources/`，Windows 桌面端读取可执行文件旁的配置。后端服务读取各自**当前工作目录**中的 `config.ini`。仓库提供示例文件，编辑后可以核对产物里的实际设置。macOS 签名前应确定配置内容。

## 桌面端

本机联调的最小配置如下。完整键见 [`client/config.ini.example`](../client/config.ini.example)。

```ini
[GateServer]
scheme=http
host=127.0.0.1
port=8080

[Network]
tls=false

[Storage]
localCache=true
```

连接启用了证书的服务时，将网关 `scheme` 改为 `https`，将 `Network/tls` 设为 `true`。前者用于 HTTP 网关，后者用于聊天和资源 TCP 通道。填写与证书匹配的域名，确认网关返回的聊天与资源地址也能从客户端访问。客户端日志可用 `[Log]` 的 `level`、`console`、`file` 和 `rules` 调整。

正式 macOS 包可在签名前设置 `[Storage] macKeychain=true`。使用稳定的应用标识与签名，让发布包具备对应数据保护钥匙串访问权限。启用后，先把现有缓存的同一把密钥写入钥匙串，再提交标记并清理原密钥文件。已改用钥匙串的库按标记继续从钥匙串读取。发布前用实际签名包验证首次打开、退出重进和覆盖安装后读取旧缓存。[Apple 数据保护钥匙串](https://developer.apple.com/documentation/technotes/tn3137-on-mac-keychains)

## 后端

| 服务 | 示例 | 启动时核对 |
| --- | --- | --- |
| GateServer | [配置示例](../server/services/GateServer/config.ini.example) | `[GateServer]` 对外端口，`[VerifyServer]`、`[StatusServer]` 的 RPC 地址，`[Mysql]` 和 `[Redis]` |
| VerifyServer | [配置示例](../server/services/VerifyServer/config.ini.example) | `[VerifyServer]` 监听地址，`[Redis]`，`[Email]` 的 `Host`、`Port`、`User`、`Pass`、`From` |
| StatusServer | [配置示例](../server/services/StatusServer/config.ini.example) | `[StatusServer]` RPC 地址，`[ResourceServer]` 对客户端发布的资源入口，`[chatservers] Name` 实例白名单 |
| ChatServer | [实例一](../server/services/ChatServer/config/ChatServer.ini.example)、[实例二](../server/services/ChatServer/config/ChatServer2.ini.example) | `[SelfServer]` 实例名、客户端端口、RPC 端口与发布地址，`[PeerServer]` 对端实例，`[Archive]` 归档任务 |
| ResourceServer | [配置示例](../server/services/ResourceServer/config.ini.example) | `[SelfServer]` 资源端口，`[Storage]` 文件路径与限制，`[StatusServer]` 及 `[ChatServers]` 的 RPC 配置 |

- `[Mysql]` 使用经典协议端口，示例为 3306。填写应用账号、口令和目标 `Schema`。Redis 示例使用 6380，端口和 `Passwd` 应与实际实例对应。
- 两个聊天实例各有 `[SelfServer] Name`、`Port` 和 `RPCPort`。`AdvertiseHost` 是桌面端可达的地址，`AdvertiseRpcHost` 用于服务间调用。两个实例的名称应与选路白名单和对端配置一致。
- GateServer 的 `[GateServer]`、ChatServer 和 ResourceServer 的 `[SelfServer]` 可通过 `SslCert` 和 `SslKey` 指定 PEM 文件。`SslReloadSeconds` 控制证书检查间隔。
- ResourceServer 的 `[Storage]` 配置 `Path`、`MaxFileMiB`、`QuotaMB` 及清理周期。Docker 模板将 `DOWNLOAD_KIBPS` 填入 `DownloadKiBps`。调整文件大小上限时需同时核对客户端检查和服务端设置。
- 服务日志由 `[Log]` 的 `Level`、`Dir`、`FileMaxMB`、`FileCount`、`Console` 控制，默认文件目录为各服务工作目录下的 `logs/`。

## Docker 环境

Compose 读取 [`.env.example`](../server/deploy/docker/.env.example) 对应的 `.env`。启动脚本把环境变量填入 [配置模板](../server/deploy/docker/config-templates/)，生成产物目录中的配置。编辑 `.env` 后用 `docker compose up -d` 应用。

| 环境变量 | 用途 |
| --- | --- |
| `PUBLIC_HOST`、`GATE_PORT` | 客户端可达的域名（须与证书一致）、网关端口 |
| `TLS_REQUIRED` | 为 `1` 时必须提供证书和私钥，两者齐备时启用 TLS |
| `MYSQL_ROOT_PASSWORD`、`MYSQL_APP_PASSWORD`、`REDIS_PASSWORD` | 数据库管理员、应用账号和 Redis 口令 |
| `MYSQL_HOST_PORT`、`REDIS_HOST_PORT` | 映射到宿主机回环的端口，本机已占用时改这里 |
| `EMAIL_HOST`、`EMAIL_PORT`、`EMAIL_USER`、`EMAIL_PASS`、`EMAIL_FROM` | 验证码邮件的 SMTP 设置 |
| `YUNJIAN_REPO`、`YUNJIAN_BRANCH`、`AUTO_PULL` | 代码来源、分支、启动时是否更新已有工作树 |
| `BUILD_JOBS`、`DOWNLOAD_KIBPS` | 容器内构建并行度、单个下载连接限速 |
| `YUNJIAN_IMAGE`、`MYSQL_IMAGE`、`REDIS_IMAGE` | 三个镜像名，须与导入镜像时一致 |

业务容器通过 compose 网络内的服务名连接依赖：`mysql:3306` 与 `redis:6380`，由 `docker-compose.yml` 固定。

端口、证书和日常操作见 [Docker 部署](12-deployment.md)。

## 端口分配速查

| 地址或端口 | 本地样例 | Docker | 谁要访问 |
| --- | --- | --- | --- |
| 网关 | 8080 | `GATE_PORT`，示例 8843 | 桌面端 |
| 聊天实例一、二 | 8090、8091 | 8090、8091 直接映射 | 桌面端 |
| 资源服务 | 9090 | 9090 直接映射 | 桌面端 |
| VerifyServer、StatusServer | 50051、50052 | 仅 compose 网络 | GateServer、ChatServer、ResourceServer 按依赖访问 |
| ChatServer 内部 gRPC | 50055、50056 | 仅 compose 网络 | ChatServer、StatusServer、ResourceServer |
| MySQL 经典协议 | 3306 | 独立容器，仅映射宿主机回环 | 业务容器按服务名访问，宿主机可经隧道管理 |
| Redis | 6380 | 独立容器 6380，仅映射宿主机回环 | 业务容器按服务名访问，宿主机可经隧道管理 |

### 一套配置中需要一致的值

- **登录与资源地址**。客户端配置的是网关入口，网关动态返回聊天和资源入口。部署时确认客户端能分别访问三个地址，对应证书也能通过验证。
- **实例名与内部地址**。StatusServer 白名单、ChatServer 自己的实例名称、对端配置及 ResourceServer 的聊天实例列表应对应同一组名称。
- **MySQL 与 Redis**。聊天实例、网关和资源服务应指向同一套业务数据库。需要令牌或验证码的服务应使用同一套 Redis。
- **路径与证书**。工作目录决定 INI 和相对路径的解释。Docker 模板使用容器内路径，宿主机通过证书目录挂载，资源文件通过命名卷保存。
