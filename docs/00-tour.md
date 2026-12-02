# 00 · 项目导览

云笺的主线是从一个桌面账号登录，到消息被另一台设备收到。沿这条链路阅读，可以依次遇到网关、在线路由、长连接、数据存储和实时推送。文件上传走独立通道，但最后会与同一个聊天会话关联。

## 从界面认识业务

| 第一次体验 | 可观察到的行为 | 源码和文档 |
| --- | --- | --- |
| 用两个账号登录 | 网关返回聊天和资源地址，桌面端建立聊天连接 | [客户端设计](06-client.md) · [网关](07-gate-server.md) · [状态服务](08-status-server.md) |
| 搜索对方并添加好友 | 申请进入新朋友列表，接受后双方各有好友关系 | [好友逻辑](../server/services/ChatServer/logic/LogicSystemFriend.cpp) |
| 发送文本、读取和撤回 | 发送端先收到服务器回执，对端在线时收到推送 | [聊天服务](09-chat-server.md) |
| 创建群并调整成员 | 用不同账号观察成员权限、群系统消息和会话变化 | [群逻辑](../server/services/ChatServer/logic/LogicSystemGroup.cpp) |
| 发文件，在另一端下载 | 消息先进入发送中的状态，文件就绪后接收端才呈现资源 | [资源服务](11-resource-server.md) |
| 重启或换一台设备 | 当前设备可先显示本地缓存，新设备从在线历史窗口同步 | [数据模型](04-data-model.md) |

## 本地体验和开发顺序

1. 按 [02 构建与本地运行](02-build.md) 准备后端和桌面端。先测网关的 `/healthz`，然后从客户端登录。
2. 使用两个专用账号测试添加好友、单聊和文件传输。想从没有关系和会话的场景开始时，用 [空关系快照](../backup/yunjian_clean.sql)。
3. 打开 [01 系统架构](01-architecture.md)，顺着客户端通道找对应服务。定位到消息编号或字段时，查 [03 协议参考](03-protocol.md)。
4. 改动功能时，从 [14 测试与验收](14-testing.md) 选择可以重复执行的测试，再用双客户端验证界面和在线状态。

## 日常改动从哪里进入

| 想做的事 | 阅读入口 |
| --- | --- |
| 修改会话列表、时间线或搜索 | [客户端设计](06-client.md) 中的页面、模型和历史定位 |
| 修改注册、重置密码或注销 | [GateServer](07-gate-server.md) 和 [VerifyServer](10-verify-server.md) |
| 修改登录接管或跨实例选路 | [StatusServer](08-status-server.md) 和 [ChatServer](09-chat-server.md) |
| 添加新的聊天指令 | [协议参考](03-protocol.md) 的编号、校验、回执和推送约定 |
| 调整数据库字段或查询 | [数据模型](04-data-model.md) 中的索引、写入约束和快照 |
| 修改文件上传或下载规则 | [ResourceServer](11-resource-server.md) 的传输状态和授权 |
| 自托管或排查线上故障 | [Docker 部署](12-deployment.md) · [故障排查](15-troubleshooting.md) |
