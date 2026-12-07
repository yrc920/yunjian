# 03 · 协议参考

客户端先经 HTTP 网关取得 UID、登录令牌和连接地址，再分别连接聊天与资源服务。聊天连接使用 JSON，资源连接使用 JSON 头和二进制分片。公网部署时，三个通道都由 TLS 保护。

编号、枚举和帧大小见 [`Protocol.h`](../server/common/protocol/Protocol.h)。字段校验分别在 [网关路由](../server/services/GateServer/http/LogicSystem.cpp)、[聊天请求校验](../server/services/ChatServer/protocol/RequestValidation.h) 和 [资源处理](../server/services/ResourceServer/transfer/ResourceHandler.cpp)。

## 网关 HTTP

POST 请求体使用 `application/json`。认证接口以响应中的 `error` 表示结果，`0` 为成功。按客户端逻辑构造 `passwd` 和 `confirm`，字段使用 [AuthService 中的口令表示](../client/core/service/authservice.cpp)。

| 方法及路径 | 请求字段 | 成功响应或行为 |
| --- | --- | --- |
| GET `/healthz` | 无 | 返回 `status`、`mysql`、`redis`、`uptime_seconds`。依赖异常时返回 HTTP 503 |
| POST `/get_verifycode` | `email` | 返回 `email`，验证码发往邮箱 |
| POST `/user_register` | `email`、`user`、`passwd`、`confirm`、`verifycode` | 返回 `uid`、`email`、`user` |
| POST `/reset_pwd` | `email`、`user`、`passwd`、`verifycode` | 更新密码，撤销登录令牌和在线会话 |
| POST `/user_login` | `email`、`passwd` | 返回 `uid`、`email`、`token`、`host`、`port`、`res_host`、`res_port` |
| POST `/resume_chat` | `uid`、`token` | 返回 `uid` 和两条 TCP 通道的地址，随后仍需发送聊天登录帧 |
| POST `/close_account` | `uid`、`token`、`passwd` | 成功时返回 `uid`。名下还有群聊时返回 `1019` 和待处理的 `groups` |

## TCP 帧

![聊天和资源的帧字段图，标明帧头、JSON 和资源分片的长度](assets/wire-format.png)

所有帧头整数按网络字节序传输。聊天正文是 UTF-8 JSON 对象，客户端请求正文最多 8 KiB，服务端响应正文最多 65,531 字节。资源正文最多 128 KiB，其中内层 JSON 头最多 8 KiB，数据分片最多 64 KiB。资源同步请求和下载请求只带 JSON 头。

应答编号为请求编号加一。推送使用独立编号，可能先于关联的应答到达。客户端应按编号处理帧，并以 `thread_id`、服务端消息号或客户端生成的消息标识归并状态。

### 聊天通道

下面列出每个客户端命令和常用请求字段。请求中声明操作者时，UID 需与连接绑定的账号一致。

| 请求 / 应答 | 操作 | 常用字段 |
| --- | --- | --- |
| 2001 / 2002 | 聊天登录 | `uid`、`token` |
| 2003 / 2004 | 心跳 | `fromuid` |
| 2005 / 2006 | 主动登出 | 空对象 |
| 3001 / 3002 | 搜索用户 | 字符串 `uid`，可填 UID 或用户名 |
| 3003 / 3004 | 申请好友 | `uid`、`touid`、`applyname`、`bakname`、可选 `tags` |
| 3006 / 3007 | 同意好友 | `fromuid`、`touid`、`back`、可选 `tags` |
| 3009 / 3010 | 删除本人侧好友关系 | `touid` |
| 3011 / 3012 | 更新好友备注和标签 | `touid`、`remark`、可选 `tags` |
| 3013 / 3014 | 拉取对方资料 | `touid` |
| 3016 / 3017 | 更新本人资料 | `nick`、`desc`、`sex` |
| 3018 / 3019 | 好友分页 | `after_uid` |
| 4001 / 4002 | 打开单聊 | `fromuid`、`touid` |
| 4003 / 4004 | 会话列表分页 | `fromuid`、`thread_id`、可选 `last_time` |
| 4005 / 4006 | 消息分页及变更同步 | `fromuid`、`thread_id`、`message_id`、可选 `changes`、`request_id` |
| 4007 / 4008 | 发送文本或合并转发 | `fromuid`、会话目标、`text_array` |
| 4010 / 4011 | 登记图片消息 | `fromuid`、会话目标、`md5`、`name`、`token`、`unique_id` |
| 4013 / 4014 | 登记视频或文件消息 | 图片登记字段，另有 `msg_type`、`file_name`、`file_size`、可选 `thumb` |
| 4016 / 4017 | 推进已读游标 | `thread_id`、`message_id` |
| 4019 / 4020 | 撤回消息 | `message_id` |
| 5001 / 5002 | 创建群 | `fromuid`、`name`、`members` |
| 5003 / 5004 | 读群资料和成员 | `fromuid`、`thread_id`、可选 `offset` |
| 5005 / 5006 | 修改群资料或个人设置 | `fromuid`、`thread_id`、`action`、`value`。免打扰带 `request_id`，应答原样返回 |
| 5007 / 5008 | 管理群成员 | `fromuid`、`thread_id`、`action`，按操作带 `members` 或 `target` |

- **通过好友申请**后，同意方的应答 `3007` 和申请方的推送 `3008` 都包含 `back`、`tags`，取各接收者给对方设置的备注与标签。
- **会话目标**根据单聊或群聊设置。单聊用 `touid`，群聊用 `thread_id`、`thread_type: 2` 和 `touid: 0`。单聊类型为 `1`。
- **消息条目**通过 `text_array` 提交，每项含 `msgid` 和 `content`，可选 `type`。`0` 为文本，`7` 为合并转发，后者的正文是聊天记录快照。图片、视频、文件、群系统消息的类型依次为 `1`、`2`、`3`、`4`。
- **历史游标**指定 `4005` 从哪里继续取消息。使用 `changes: true` 时，`message_id` 字段传入最后同步的变更序号。回包仍用 `change_seq` 标识每条记录的变更位置。按 `load_more` 继续取页。
- **群资料**可通过这些操作更新，支持 `name`、`notice`、`icon`、`nickname`、`mute`。成员操作支持 `invite`、`remove`、`set_admin`、`unset_admin`、`transfer_owner`、`leave`、`dismiss`。角色编号为成员 `0`、管理员 `1`、群主 `2`。

| 服务端推送 | 事件 |
| --- | --- |
| 2007 | 当前连接被要求下线。`reason: 5` 表示账号暂停使用 |
| 3005、3008、3015 | 好友申请、通过申请、资料变化 |
| 4009、4012、4015 | 文本消息、图片就绪、视频或文件就绪 |
| 4018、4021 | 对端已读、消息撤回 |
| 5009 | 群资料或成员变化 |

### 资源通道

| 请求 / 应答 | 操作 | 关键字段 |
| --- | --- | --- |
| 6001 / 6002 | 上传文件分片 | `uid`、`token`、`md5`、`name`、`seq`、`trans_size`、`total_size`、`last`。聊天附件附关联消息信息 |
| 6003 / 6004 | 查询上传进度 | `uid`、`token`、`md5` |
| 6005 / 6006 | 下载或断点续传 | `uid`、`token`、`owner_uid`、`name`、`seq`。聊天附件附 `message_id`，续传可带 `download_key` |
| 6007 / 6008 | 上传头像分片 | 使用上传分片的通用字段 |

`seq` 从 1 起算，`trans_size` 是本片写入后的累计字节数。聊天附件用登记消息的回执关联资源，下载时由服务端验证消息、资源和请求者之间的关系。授权细节见 [安全与使用边界](13-security.md)。

## 内部 gRPC

| 服务 | 常用接口 |
| --- | --- |
| `VerifyService` | `GetVerifyCode` |
| `StatusService` | `GetChatServer`、`AllocateSession`、`RenewSessions`、`ReleaseSession`、`LookupRoute`、`BatchLookupRoute`、实例注册与排空 |
| `ChatService` | `KickSession`、好友和资料推送、`NotifyTextChatMsg`、`NotifyImageUploaded`、`NotifyChatEvent`、`NotifyGroupEvent` |

完整消息结构见 [`message.proto`](../server/proto/message.proto)。

## 排查时常见的业务码

| 值 | 含义 |
| --- | --- |
| 1001 | JSON 或字段格式错误 |
| 1003 / 1004 | 验证码过期 / 不匹配 |
| 1009 / 1010 | 登录凭据不匹配 / 令牌无效 |
| 1012 / 1013 | 超过撤回时间 / 当前请求无撤回权限 |
| 1014 / 1015 / 1016 | 好友关系无效 / 群或成员不可用 / 群操作权限不足 |
| 1019 / 1020 | 仍拥有活跃群 / 账号已注销 |
| 1022 / 1023 | 验证码请求过于频繁 / 邮件发送失败 |
| 1024 | 账号暂停使用 |
| 1101 / 1102 / 1103 | 服务暂不可用 / 会话已被接管 / 租约过期 |
| 1105 / 1106 | 请求过于频繁 / 响应超过单帧上限 |
| 1201–1210 | 资源查找、写入、分片校验或配额错误 |

## 交互示例

下列 JSON 代表指定编号的正文，聊天帧还需按上面的格式附带消息号与长度。UID、聊天编号和消息号是示例值。

### 发送单聊文本

编号 `4007`。客户端为一条内容生成 `msgid`，在由于断线等原因重发同一条消息时复用这个标识。

```json
{
  "fromuid": 1101,
  "touid": 1102,
  "thread_id": 42,
  "thread_type": 1,
  "text_array": [
    { "msgid": "client-7b36c1", "content": "明天下午见", "type": 0 }
  ]
}
```

成功回执 `4008` 的 `text_array` 与输入标识对应，写入后带服务器分配的 `message_id`。对端在线时接收 `4009`，从相同的会话及消息号归并显示。群消息改用群的 `thread_id`、`thread_type: 2`、`touid: 0`，需要提及成员时使用 `mentions`。

### 恢复一段在线历史

编号 `4005`。下面请求会话 42 中消息 125 之后的内容。

```json
{
  "fromuid": 1101,
  "thread_id": 42,
  "message_id": 125,
  "changes": false,
  "request_id": 9
}
```

`4006` 回显 `thread_id` 和 `request_id`，并带 `text_array` 和 `load_more`。使用 `changes: true` 时，复用 `message_id` 这一请求字段传最后一条已知的变更序号。翻后续页时，分别用返回的 `message_id` 或 `change_seq` 推进相应游标。

### 分页和状态回执

| 交互 | 响应定位字段 | 连续处理 |
| --- | --- | --- |
| 会话列表 | `thread_list`、`load_more` | 按顺序从本页末项取活动时间及 `thread_id` |
| 消息与变更 | `text_array`、`request_id`、`load_more` | 区分普通历史和变更页，使用相应游标 |
| 好友列表 | 参考 `3019` 响应和 `after_uid` | 用好友 UID 游标继续查询 |
| 同步心跳 | `sync_threads`、`sync_next` | 心跳正文带 `sync_after` 时可取得摘要，按回包续取 |
| 资源同步 | `seq`、`trans_size`、`total_size` | 从最后已落盘位置继续发送 |
| 资源下载 | `seq`、`download_key` | 归并到请求任务，处理结束分片或发起下一段 |

## 增加协议指令时

1. 在 [公共编号定义](../server/common/protocol/Protocol.h) 配置请求、应答或推送的独立编号。
2. 业务入口校验身份、字段类型与负载上限，明确哪些字段可以复用为空值或首个游标。
3. 服务端逻辑与客户端分别接入请求、应答和异步推送。会话和消息状态必须能在推送先到或回执先到两种情况下合并。
4. 更新协议测试。修改二进制帧时需同时验证聊天或资源的真实拆包路径。 [客户端网络层](../client/network/) · [测试与验收](14-testing.md)
