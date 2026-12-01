# 14 · 测试

前端和后端分别从自己的 CMake 工程运行 CTest。测试实现使用 C++，客户端用 QtTest，服务端用仓库内的小型断言辅助。新用例应覆盖可重复验证的行为，临时联调和压测放在临时目录，验证后清理。

## 14.1 客户端

在仓库根目录执行：

```bash
cd client
cmake --preset macos-clang -DBUILD_TESTING=ON
cmake --build --preset macos-clang
ctest --preset macos-clang
```

| CTest 用例 | 覆盖 |
| --- | --- |
| `client.unit.local_store` | SQLite 双向分页、只读连接搜索、同步游标、已读回放、本机删除防回放、账号隔离和发送回执合并 |
| `client.ui.chat_timeline` | 实际聊天列表的跟随最新、前插锚点、搜索定位后继续翻页 |

缓存用例使用 Qt 测试数据目录和随机应用名，结束时清理测试库。列表用例离屏运行，加载实际的 `ChatTimeline.qml`，用 C++ 构造消息模型和输入事件。Windows 使用 `windows-mingw` 预设，需要安装 Qt 的 Test 模块与 QSQLITE 驱动。

## 14.2 服务端

在仓库根目录执行：

```bash
cd server
cmake --preset macos-clang -DBUILD_TESTING=ON -DYUNJIAN_ENABLE_INTEGRATION_TESTS=OFF
cmake --build --preset macos-clang
ctest --preset macos-clang
```

| CTest 用例 | 覆盖 |
| --- | --- |
| `server.unit.request_validation` | 请求字段、身份检查、群聊动作与资源元数据 |
| `server.unit.protocol_limits` | 大端字节序、帧长、UTF-8 和 MySQL 有符号与无符号取值 |
| `server.unit.resource_frame` | 资源帧往返、原始负载和文件名校验 |

服务端单元测试不依赖 MySQL、Redis 或运行中的服务。使用 `ctest -N` 查看注册的用例，使用 `ctest -L unit` 或 `ctest -R resource` 缩小范围。

## 14.3 服务端集成测试

启动一套专用的本地网关、状态、聊天和资源服务，配置独立的 MySQL schema、Redis 和资源目录。将 `backup/yunjian.sql` 导入测试库。测试使用两个演示账号，必要时通过真实好友接口建立关系，并写入测试会话、消息和资源。

```bash
cd server
cmake --preset macos-clang -DBUILD_TESTING=ON -DYUNJIAN_ENABLE_INTEGRATION_TESTS=ON
cmake --build --preset macos-clang
YUNJIAN_TEST_STORAGE=/path/to/test-resource-storage ctest --preset macos-clang -L integration
```

| CTest 用例 | 覆盖 |
| --- | --- |
| `server.integration.chat_flow` | 双账号登录、重新寻址、心跳同步摘要、幂等重试、实时已读、撤回增量、长消息分页与登出 |
| `server.integration.group_flow` | 建群、改名、消息历史、群主转让与解散。可用一次性账号覆盖注销流程 |
| `server.integration.resource_flow` | 同文件双账号交错上传、独立续传、下载令牌，以及撤回或退群后的下载权限 |

| 环境变量 | 默认值与用途 |
| --- | --- |
| `YUNJIAN_TEST_GATE` | `127.0.0.1:8080`。聊天和资源地址由网关登录响应返回 |
| `YUNJIAN_TEST_EMAIL` / `YUNJIAN_TEST_PASSWD` | `456@456.com` / `745230` |
| `YUNJIAN_TEST_PEER_EMAIL` / `YUNJIAN_TEST_PEER_PASSWD` | `123@123.com` / `745230` |
| `YUNJIAN_TEST_STORAGE` | 本机运行时可填测试 ResourceServer 的资源根目录，用于清理用例生成的文件 |
| `YUNJIAN_TEST_CLOSE_DISPOSABLE_USER` | 默认关闭。设置为 `1` 后，群聊用例会验证群主被拦截、转让后注销，以及旧令牌失效。仅对隔离测试库中的一次性 `YUNJIAN_TEST_EMAIL` 账号启用 |
| `YUNJIAN_TEST_RESET_CODE` / `YUNJIAN_TEST_RESET_NAME` | 可选。为一次性账号在隔离 Redis 准备验证码后，群聊用例还会验证改密踢下线、旧令牌和已用验证码失效 |

密码参数沿用客户端发送的 XOR 形式。启用集成测试后，连接或登录失败会记为失败。同一套 CTest 中共用账号的用例会串行运行。测试群结束时解散，测试消息等数据随专用库一起清理。

## 14.4 维护用例

前端把回归写在 `client/tests/` 对应的 QtTest 类。后端纯逻辑放在 `server/tests/unit/`，真实协议流程放在 `server/tests/integration/`。服务端用 `CHECK` 或 `CHECK_EQ` 报出失败位置，每个套件在 `main` 中显式列出用例。集成测试复用 `TestClient` 收发请求和推送。

正式构建可在新的构建目录中配置 `-DBUILD_TESTING=OFF`。发版前再用真实客户端检查自动登录、跨实例重连、邮件、证书和系统文件对话框。
