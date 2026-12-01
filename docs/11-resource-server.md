# 11 · ResourceServer

ResourceServer 负责头像与聊天资源（图片、视频、文件）的分片上传、断点续传与下载。它使用独立的 TCP 连接与帧格式，不参与聊天消息的 JSON 帧。

## 11.1 进程与线程

```mermaid
flowchart TB
    A["CServer<br/>acceptor"] --> IO["IOContextPool<br/>每连接读写"]
    IO --> L["LogicWorker × 4<br/>按 session_id 哈希"]
    L --> F["FileWorker × 4<br/>按文件名哈希"]
    L --> D["DownloadWorker × 2<br/>按文件名哈希"]
    F --> Disk[("资源目录")]
    D --> Disk
    L --> R[("Redis 进度")]
    F --> C["ChatServer gRPC<br/>通知资源就绪"]
```

- **逻辑线程**：解析帧、鉴权、校验序号与配额；
- **落盘线程**：同一文件固定到一个线程，避免并发写产生空洞；
- **下载线程**：读文件分片；
- **清理线程**：分批回收超期的分片和无引用资源。

## 11.2 帧格式

| 字段 | 长度 | 说明 |
| --- | --- | --- |
| `msg_id` | 2 字节，大端 | 6001 / 6003 / 6005 / 6007 及其响应 |
| `length` | 4 字节，大端 | 包体总长度（JSON 头 + 数据） |
| `header_len` | 4 字节，大端 | 后续 JSON 头的字节数 |
| `json` | `header_len` 字节 | 紧凑 JSON，字段随消息号变化 |
| `data` | `length - 4 - header_len` | 原始分片，可为空 |

| 项 | 值 |
| --- | --- |
| 分片大小 | 64 KB |
| 单帧上限 | 128 KB |
| 单文件上限 | 默认 100 MiB，可用 ResourceServer 的 `[Storage] MaxFileMiB` 配置 |
| 上传请求 | JSON 头 + 原始分片 |
| 下载响应 | JSON 头 + 原始分片 |

请求与回包使用同一种包体结构，客户端只有一套拆帧代码。

## 11.3 消息

| 请求 | 响应 | 用途 |
| --- | --- | --- |
| 6001 | 6002 | 通用文件 / 聊天资源分片上传 |
| 6003 | 6004 | 查询续传进度 |
| 6005 | 6006 | 分片下载 |
| 6007 | 6008 | 头像上传（最后一片写 `user.icon`） |

字段定义见 [03 通信协议](03-protocol.md#38-资源通道)。

## 11.4 上传

```mermaid
sequenceDiagram
    autonumber
    participant C as 客户端
    participant L as 逻辑线程
    participant F as 落盘线程
    participant R as Redis
    participant DB as MySQL
    participant Chat as ChatServer

    C->>L: 6001 seq=1（首片）
    L->>L: 校验名字 / 大小 / token / 配额
    L->>L: 登记 FileInfo（内存）
    L->>F: 写 .part
    F-->>C: 6002 trans_size
    loop seq=2..N-1
        C->>L: 6001
        L->>L: 校验 seq 连续
        L->>F: 追加写
        L->>R: 每 16 片或 1MB 落进度
        F-->>C: 6002
    end
    C->>L: 6001 last=1
    L->>F: 写最后一片并改名
    F->>DB: 头像写 user.icon
    F->>Chat: gRPC NotifyImageUploaded
    Chat->>DB: upload_state=1
    Chat-->>接收方: 4012 / 4015
    F-->>C: 6002
```

关键约束：

| 检查 | 规则 |
| --- | --- |
| 资源名 | 聊天附件使用上传者 UID、内容摘要和扩展名 |
| 文件名 | 不允许路径分隔符，长度受限 |
| 偏移 | `trans_size == seq × 64KB`（最后一片除外） |
| `last` | 只在 `trans_size == total_size` 时为 1 |
| 序号 | 后续分片必须等于 `accepted_seq + 1` |
| 配额 | 首片同时计算已用空间和在途上传预留空间 |
| 续传 | 绑定首次请求的文件、总大小、摘要与消息 ID |

### 落盘与续传

- 上传期间写 `<资源名>.<续传键>.part`，完整内容通过摘要校验后改为正式资源名。
- 续传记录按上传者与续传键隔离，Redis TTL 为一小时。换连接可先发 6003 读取已落盘进度。
- 已有完整文件通过摘要比对后可直接复用，每条引用它的消息独立确认成功。

## 11.5 下载

```mermaid
sequenceDiagram
    autonumber
    participant C as 客户端
    participant L as 逻辑线程
    participant D as 下载线程

    C->>L: 6005 {uid, token, owner_uid, name, seq}
    L->>L: 校验 token 与下载权限
    alt 允许
        L->>D: 读取第 seq 片
        D-->>C: 6006 JSON 头 + 数据
    else 拒绝
        L-->>C: 6006 {error:1201}
    end
```

- `seq` 从 1 开始，偏移 `(seq-1) × 64KB`；
- `is_last=1` 表示最后一片；
- 拒绝时对外统一返回 `1201`（FileNotExists），不暴露文件是否存在。

## 11.6 下载鉴权

```mermaid
flowchart LR
    A["请求者 uid"] --> B{"是文件归属人?"}
    B -->|"是"| OK["允许"]
    B -->|"否"| C{"是对方当前头像?"}
    C -->|"是"| OK
    C -->|"否"| D{"与归属人共处<br/>未解散会话?"}
    D -->|"是"| OK
    D -->|"否"| NO["拒绝 1201"]
```

下载请求携带消息 ID。每片按该消息的发送者、资源名、会话成员资格、撤回状态和上传状态校验。仍在有效会话里的既有消息可从归档校验附件权限。

## 11.7 存储布局与清理

| 路径 | 内容 |
| --- | --- |
| `storage/<uid>/<md5>.jpg` | 图片原图 |
| `storage/<uid>/<md5>.mp4` | 视频本体 |
| `storage/<uid>/<原文件名>.pdf` | 文件本体 |
| `storage/<uid>/<name>.<续传键>.part` | 上传中的临时文件，完成后改名 |

| 项 | 规则 |
| --- | --- |
| 路径 | `<Storage.Path>/<上传者 uid>/<资源名>` |
| 清理 | 每轮分批检查。分片默认保留 24 小时，正式文件默认等待 48 小时。查不到有效引用时回收 |

资源回收会核对热库和归档消息、个人头像以及群头像。数据库读取失败或资源元数据无法解析时会保留文件。可通过 `[Storage] StaleUploadHours`、`OrphanGraceHours` 与 `SweepMinutes` 调整周期。
| 配额 | 按用户目录递归统计已用空间 |
| 删除 | 删除好友、撤回消息都不会删除文件；由配额与人工维护控制 |

## 11.8 头像与群头像

- **个人头像**：走 6007，最后一片落盘后更新 `user.icon` 并刷新资料缓存，然后通过 ChatServer 广播 3015。
- **群头像**：走 6001 通用上传（`message_id=0`），上传完成后由客户端调用 5005 `action=icon` 写 `conversation.icon/icon_owner`，再广播 5009。
- 群头像同样存放在上传者目录；下载时用 `icon_owner` 定位。

## 11.9 错误码

| 码 | 场景 |
| --- | --- |
| 1201 | 传输记录不存在（也用于下载被拒） |
| 1202 | 进度写 Redis 失败 |
| 1203 | 文件不可写 |
| 1204 | 分片数据与偏移不一致 |
| 1205 | 文件名非法 |
| 1206 | 超过配置的上传上限 |
| 1207 | 分片序号不连续 |
| 1208 | 源文件不可读 |
| 1209 | 偏移越界 |
| 1210 | 超出用户配额 |

## 11.10 配置

```ini
[SelfServer]
Port = 9090
SslCert =
SslKey =
SslReloadSeconds = 60

[Storage]
Path = storage
QuotaMB = 1024
StaleUploadHours = 24
SweepMinutes = 60

[Mysql]
Host = 127.0.0.1
Port = 3306
User = root
Passwd = 123456
Schema = yunjian

[Redis]
Host = 127.0.0.1
Port = 6380
Passwd = 123456

[StatusServer]
Host = 127.0.0.1
Port = 50052

[ChatServers]
Servers = chatserver1,chatserver2
```

## 11.11 运维要点

| 现象 | 检查 |
| --- | --- |
| 上传到 99% 失败 | 配额、磁盘空间、`.part` 是否被清理 |
| 下载 1201 | 文件是否已上传完成、请求者与归属人是否共处会话 |
| 头像不更新 | `user.icon` 是否写入、3015 是否广播、客户端缓存是否命中旧文件 |
| 磁盘持续增长 | 调整 `QuotaMB`；检查僵尸 `.part` 与历史资源 |
| 暂停后无法续传 | `file_upload_<uid>_<md5>` 是否仍在 1 小时 TTL 内 |
