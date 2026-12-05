# 14 · 测试与验收

客户端用 Qt Test，服务端用 C++ 测试程序，两者都由 CTest 运行。默认开启 `BUILD_TESTING`。服务端协议集成测试需另外启用。

## 客户端

在 `client/` 执行。以下使用 macOS Debug 预设，先准备 [本地运行](02-build.md) 所述的 Qt 6.8 环境。

```sh
cmake --preset macos-clang
cmake --build --preset macos-clang
ctest --preset macos-clang
```

| 测试 | 覆盖 |
| --- | --- |
| `client.unit.local_store` | 临时 SQLite 中的会话、消息、已读、变更以及联系人和群数据 |
| `client.ui.chat_timeline` | QML 时间线的跳转定位、补页锚点及底部跟随，使用离屏和软件渲染 |

可用 `ctest --test-dir build/macos-clang -L unit --output-on-failure` 或 `-L ui` 单独执行一组。测试入口在 [`client/tests/`](../client/tests/)。

## 服务端

在 `server/` 执行，先设置 [本地运行](02-build.md) 中的 `VCPKG_ROOT`。

```sh
cmake --preset macos-clang
cmake --build --preset macos-clang
ctest --test-dir build/macos-clang -L unit --output-on-failure
```

单元测试覆盖聊天字段校验、协议帧大小与应答编号、资源帧和路径校验，可以在服务未启动时执行。

### 协议集成测试

用专用 MySQL 测试库、Redis 和两个可登录的测试账号启动完整服务栈。可以导入 [`yunjian_clean.sql`](../backup/yunjian_clean.sql)。测试在需要时建立好友关系，并产生消息、群和资源记录。联调数据可能留在测试库中。

```sh
cmake --preset macos-clang -DYUNJIAN_ENABLE_INTEGRATION_TESTS=ON
cmake --build --preset macos-clang
export YUNJIAN_TEST_GATE=127.0.0.1:8080
ctest --test-dir build/macos-clang -L integration --output-on-failure
```

集成客户端使用本机明文 HTTP 和 TCP。测试账号配置见 [`TestClient.cpp`](../server/tests/integration/TestClient.cpp)，也可通过当前测试进程的环境覆盖。

| 变量 | 用途 |
| --- | --- |
| `YUNJIAN_TEST_EMAIL`、`YUNJIAN_TEST_PASSWD` | 主测试账号 |
| `YUNJIAN_TEST_PEER_EMAIL`、`YUNJIAN_TEST_PEER_PASSWD` | 第二个测试账号 |
| `YUNJIAN_TEST_STORAGE` | 可选，ResourceServer 的存储目录，用于额外检查资源落盘 |
| `YUNJIAN_TEST_CLOSE_DISPOSABLE_USER` | 设为 `1` 时启用一次性账号的注销分支 |
| `YUNJIAN_TEST_RESET_CODE`、`YUNJIAN_TEST_RESET_NAME` | 为一次性账号提供验证码和用户名时，覆盖其改密分支 |

| 测试 | 主要场景 |
| --- | --- |
| `server.integration.chat_flow` | 网关健康与登录、重连、身份校验、好友、单聊、已读和撤回 |
| `server.integration.group_flow` | 群资料、成员权限、转让、退群与解散。启用一次性账号分支后覆盖群主注销限制和注销流程 |
| `server.integration.resource_flow` | 文件分片上传、续传、下载授权、撤回和群成员权限 |

启用一次性账号分支时，单独以 `ctest --test-dir build/macos-clang -R server.integration.group_flow --output-on-failure` 运行群聊测试。这个分支会注销主测试账号，其他测试还要使用它时需先重置测试库。

测试入口在 [`server/tests/`](../server/tests/)。

## 双客户端手动验收

| 场景 | 检查点 |
| --- | --- |
| 账号 | 邮件投递、注册、登出、自动登录、改密后的重新认证。用独立账号验证注销和群主限制 |
| 单聊 | 两端同时在线收发，检查已读反馈、未读定位、撤回和被撤回附件的重新下载 |
| 群聊 | 建群、邀请、提及、转让、退群、解散，确认退群后无法重新下载群附件 |
| 桌面交互 | 普通和窄窗口、浅色和深色主题下的搜索、浮层切换、草稿和会话选中状态 |
| 原生窗口 | macOS 红绿灯位置与全屏，Windows 拖动、缩放、最大化恢复和 Windows 11 贴靠布局。两端都检查登录与聊天切换、托盘恢复及不同主题 |
| 历史同步 | 实时收消息时向上翻历史，验证滚动位置。重连后确认消息与状态补齐，再用独立设备或系统用户验证新设备历史 |
| Docker | 从服务端探活到客户端双向收发。公开环境用实际证书域名验证网关、聊天和资源连接 |

## 按改动选择测试

| 改动范围 | 优先运行 | 追加检查 |
| --- | --- | --- |
| 请求体、编号、帧限制 | `server.unit.request_validation`、`server.unit.protocol_limits`、`server.unit.resource_frame` | 用正常客户端从编码到应答走一遍 |
| 好友、单聊、收消息与读状态 | `server.integration.chat_flow` | 两个账号同时在线与一方掉线后补历史 |
| 建群、成员、转让和注销 | `server.integration.group_flow` | 有群主身份的账号和已转让群的一次性账号 |
| 资源帧、分片、权限 | `server.integration.resource_flow` | 人工中断恢复，撤回或退群后尝试重新下载 |
| SQLite、增量游标 | `client.unit.local_store` | 已有缓存打开、切换账号和历史搜索 |
| 聊天滚动、未读分界、定位 | `client.ui.chat_timeline` | 两端收发时切换浅色、深色与窄窗口 |

要复现跨实例投递，验证参与测试的两个账号实际连接到不同的聊天实例，可在网关登录日志或客户端取得的端口中核对。默认的在线测试覆盖应用协议，证书、SMTP 投递和操作系统窗口交互仍各有对应的手动验收步骤。

### 测试环境与线上数据

集成用例会写消息、关系、群和资源，开启一次性账号分支时还会修改或注销账号。推荐每轮先导入独立库，从空关系开始再按测试需要创建关系。保留失败日志时记录端口、用例、消息编号和连接状态，凭据只通过测试进程环境或本机配置使用。
