# 04 · 数据与存储

MySQL 保存账号、联系人、会话与消息，Redis 保存在线路由和短期状态，桌面端使用 SQLite 缓存当前设备的数据。附件本体保存在 ResourceServer 管理的目录里，数据库记录引用和状态。

## MySQL

| 表 | 用途 |
| --- | --- |
| `user` | 账号、邮箱、口令哈希、公开资料和注销时间 |
| `friend` | 以 `(self_id, friend_id)` 表示单向好友关系，保存自己的备注和标签 |
| `friend_apply` | 按申请人和接收人记录好友申请 |
| `conversation` | 单聊或群聊，含群主、群资料、最近消息和会话变更序号 |
| `conversation_member` | 会话成员、角色、群昵称、免打扰与已读游标 |
| `chat_message` | 在线历史，含撤回、附件就绪和同步变更序号 |
| `chat_message_archive` | 按原消息号存储已归档的历史 |

单聊按双方 UID 计算 `dm_key`，同一对账号复用一个会话。消息保存客户端生成的 `client_msg_id`，以会话、发送者和该标识为去重键。成员的 `last_read_message_id` 只向前推进，列表据此计算未读和提及。列含义也可在导入后的数据库管理工具中查看，表结构见 [`yunjian_clean.sql`](../backup/yunjian_clean.sql)。

### 在线历史与归档

- 会话保留最近消息号和 `change_revision`，消息记录自身的 `change_seq`。设备可以分别补齐新增消息，以及已保存消息的撤回和附件就绪变化。
- 在线历史查询限定最近 365 天。ChatServer 的归档任务默认也按 365 天分批搬运，两项行为各自生效。调整归档保留参数时，在线读接口仍按源码中的查询窗口返回。
- 新设备从在线历史开始同步，归档记录不走常规客户端历史接口。已有设备仍可查看其本地保留的记录。资源下载会独立核对在线与归档消息中的附件引用，以及请求者当前的权限。

## Redis

| 键或用途 | 生命周期 |
| --- | --- |
| `utoken_<uid>` 登录令牌 | 7 天，成功建立聊天会话时续期 |
| `sess_<uid>` 在线租约 | 90 秒，由聊天实例批量续租 |
| `epoch_<uid>` 最近租约世代 | 写入时设 24 小时过期 |
| `inst_<name>` 聊天实例状态 | 常规注册和心跳设 90 秒，实例每 30 秒报告一次 |
| `code_<email>` 邮件验证码 | 10 分钟，成功使用后消费 |
| `ubaseinfo_<uid>`、`nameinfo_<name>` 账号资料快照 | 1 小时，资料更新时刷新或失效 |
| `file_upload_<uid>_<md5>` 上传进度 | 1 小时，分片进行时刷新 |
| 登录失败和发码计数 | 按限流窗口过期 |

在线路由的键名在 [`CacheKeys.h`](../server/common/cache/CacheKeys.h)，会话核对和原子更新在 [`SessionRegistry.cpp`](../server/services/StatusServer/registry/SessionRegistry.cpp)。缓存失效时，在线客户端可能需要重连或重新登录。持久聊天历史从 MySQL 读取。

## 本地 SQLite 与文件

每个账号在应用数据目录的 `users/<uid>/` 保存独立的加密 SQLite 数据库，通常为 `chat.db`。macOS 如果已存在由钥匙串加密的缓存，应用会保留原文件，并用 `chat-local.db` 重新同步服务端仍可拉取的历史。会话、消息、好友、标签、群资料和本地隐藏记录由 [`LocalStore`](../client/core/store/localstore.h) 维护。

服务端文件目录由 ResourceServer 的 `[Storage] Path` 指定，Docker 中挂载到 `resource-data` 卷。过期的上传中间文件和失去业务引用的孤立资源会由清理任务巡检。备份聊天数据时，应同时备份 MySQL 和资源目录，以保留附件引用对应的文件。

## 本地数据快照

| 文件 | 导入后的初始状态 |
| --- | --- |
| [`backup/yunjian_clean.sql`](../backup/yunjian_clean.sql) | 只有 UID 1003–1005 的测试账号，关系、会话和消息为空。UID 1001、1002 留空，新注册从 1006 开始。 |
| [`backup/yunjian.sql`](../backup/yunjian.sql) | 带账号、好友、群和聊天记录的联调快照。 |

快照导入会重建目标表，用于专用测试库。Docker 首次启动默认只初始化表结构，详见 [Docker 部署](12-deployment.md)。

## 关键索引与写入约束

![账号、单向好友、会话成员、在线消息和归档之间的关系](assets/data-model.png)

| 约束或索引 | 使用场景 |
| --- | --- |
| `user.uk_user_name`、`uk_user_email` | 按用户名搜索，按邮箱登录与校验注册冲突 |
| `friend PRIMARY (self_id, friend_id)` | 查询本人的好友和备注，检查双方是否分别保留关系 |
| `friend_apply.uk_apply_pair` | 同一申请方与接收方的申请记录复用，按双方各自的列表索引查询 |
| `conversation.uk_conversation_dm` | 单聊使用排序后的两个 UID 构造 `dm_key`，唯一键约束并发打开同一单聊 |
| `conversation.idx_conversation_owner` | 注销时快速查询活跃群主身份 |
| `conversation.idx_conversation_last`、`conversation_member.idx_member_uid` | 查当前账号参加的活跃会话，按最近活动时间与会话 ID 翻页 |
| `chat_message.uk_chat_client_msg` | 重试时根据 `(thread_id, sender_id, client_msg_id)` 查找已提交消息 |
| `chat_message.idx_chat_message_thread`、`idx_chat_changes` | 分别按消息号和变更序号同步 |
| `chat_message.idx_chat_created` | 归档任务按时间选取批次 |
| 在线消息、归档消息的 `idx_*_sender_resource` | 检查上传者名下文件是否仍被消息引用 |

外键连接在线消息及成员到会话。好友、申请、历史发送者、群主等引用通过业务规则按 UID 或会话 ID 管理。账号注销后保留 UID 和注销标识，聊天记录仍能识别历史发件人。

### 修改时容易混淆的字段

| 字段 | 含义 |
| --- | --- |
| `conversation.last_message_id` / `last_message_at` | 最新消息与活动排序所需的会话汇总 |
| `conversation.change_revision` / `chat_message.change_seq` | 会话内递增的变更标记与消息最后一次修改的位置 |
| `conversation_member.last_read_message_id` | 该成员在此会话已读到的位置。单聊的发送端读状态使用对端同一字段 |
| `chat_message.state` / `upload_state` | 是否撤回，以及资源是否就绪。撤回和上传完成各自推进对应状态 |
| `conversation.state` / `user.deleted_at` | 群或会话是否仍活跃、账号是否已注销。两者分别参与业务权限判断 |
| `conversation.icon_owner` / `chat_message.sender_id` | 资源所处的 UID 目录，供下载与无引用文件清理 |

事务内完成会话的消息提交和汇总更新。归档任务先选取并锁定一批在线消息，写入归档后再删除这批在线行。资源服务查权限与引用时会查询在线和归档表，避免归档后仍有引用的附件被误认为孤立文件。 [聊天 DAO](../server/services/ChatServer/storage/ChatDao.cpp) · [资源 DAO](../server/services/ResourceServer/storage/MysqlDao.cpp)

## SQLite 的缓存表与恢复

| 客户端数据 | 使用场景 |
| --- | --- |
| `thread` | 会话预览、排序、同步游标、草稿及本地展示 |
| `message` | 消息正文、资源元数据、服务端消息号与本地收发状态 |
| `friend`、`friend_tag` | 登录过程可预展示的联系人与标签 |
| `grp`、`group_member` | 群资料和成员的本地快照 |
| `hidden_message` | 当前设备上隐藏的消息标识，避免同步后重新展示 |

本地数据库启用 WAL，正常关闭会尝试合并 WAL。切换账号时关闭上一账号的连接，打开新账号的路径。搜索按当前设备已保存的历史查询，可以限制在单个会话。资源本地文件是否存在由客户端另行检查，聊天状态与本机已下载状态分别解释。 [SQLite 建表](../client/core/store/localstore.cpp) · [历史查询](../client/core/store/localstoremessages.cpp)

## 新增字段时的核对范围

1. 确认字段属于账号、关系、会话、成员或消息哪一层，追踪当前的写入事务和更新顺序。
2. 评估读接口是否需要一起调整索引或成员过滤，尤其是会话列表、归档与附件授权。
3. 同步更新两份 SQL 快照中的表结构。Docker 初始化脚本负责新环境建表，并在启动时应用代码中列出的结构检查。
4. 涉及客户端缓存时，对照 SQLite 的建表、读取、批量写入、搜索与同步游标。 [配置与部署](12-deployment.md) · [测试与验收](14-testing.md)
