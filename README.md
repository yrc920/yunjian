<p align="center">
  <img src="client/resources/yunjian.png" width="120" alt="云笺应用图标">
</p>

<h1 align="center">云笺 · YunJian</h1>

<p align="center"><strong>用 C++ 写成、可以自行部署的桌面即时通信系统</strong></p>
<p align="center">Qt Quick 桌面端 · 五类独立服务 · Docker 单机部署</p>

<p align="center">
  <img alt="桌面端 C++17" src="https://img.shields.io/badge/Client-C%2B%2B17-00599C?style=flat-square&amp;logo=cplusplus">
  <img alt="服务端 C++20" src="https://img.shields.io/badge/Server-C%2B%2B20-244a63?style=flat-square">
  <img alt="Qt 6.8" src="https://img.shields.io/badge/Qt-6.8-227b56?style=flat-square&amp;logo=qt&amp;logoColor=white">
  <img alt="Boost.Asio" src="https://img.shields.io/badge/Network-Boost.Asio-347397?style=flat-square">
  <img alt="gRPC" src="https://img.shields.io/badge/RPC-gRPC-176b68?style=flat-square">
  <br>
  <img alt="MySQL" src="https://img.shields.io/badge/Storage-MySQL-4479A1?style=flat-square&amp;logo=mysql&amp;logoColor=white">
  <img alt="Redis" src="https://img.shields.io/badge/State-Redis-b7443f?style=flat-square&amp;logo=redis&amp;logoColor=white">
  <img alt="SQLite" src="https://img.shields.io/badge/Cache-SQLite-357093?style=flat-square&amp;logo=sqlite&amp;logoColor=white">
  <img alt="Docker" src="https://img.shields.io/badge/Deploy-Docker-2080a6?style=flat-square&amp;logo=docker&amp;logoColor=white">
  <a href="LICENSE"><img alt="GNU GPL v3" src="https://img.shields.io/badge/License-GPL--3.0-705953?style=flat-square"></a>
</p>

<p align="center">
  <a href="#功能一览">功能</a> ·
  <a href="#系统架构">架构</a> ·
  <a href="#快速开始">快速开始</a> ·
  <a href="#技术文档">技术文档</a>
</p>

---

云笺面向希望自己运行聊天服务的团队，也适合用来阅读一套完整的 C++ IM 实现。客户端覆盖账号、联系人、单聊、群聊和附件传输。后端将账号接入、在线路由、消息、验证码和资源处理拆成五类服务，仓库部署样例启动两个聊天实例。可以在一台机器上完成从登录、跨实例投递到断线同步的联调。

客户端以 **macOS 和 Windows** 为主要桌面平台。后端提供 **macOS、Windows 和 Linux** 原生构建配置，随仓库提供的 Dockerfile 面向 **Linux amd64**。

## 功能一览

| 场景 | 已实现能力 |
| --- | --- |
| **账号与个人资料** | 邮箱验证码、注册、密码登录、自动登录、重置密码、修改昵称和头像、注销 |
| **联系人** | 按用户名或 UID 搜索、好友申请、备注、标签、单向移除好友 |
| **单聊** | 文本、图片、视频、文件、撤回、已读状态、逐条转发和合并转发 |
| **群聊** | 建群、邀请、群头像与公告、群昵称、免打扰、提及、管理员、转让和解散 |
| **桌面交互** | 会话草稿、未读定位、本地历史搜索、媒体预览、浅色与深色主题、窄窗口搜索入口 |
| **离线与恢复** | SQLite 按账号缓存会话和消息，断线重连后同步新增消息、撤回、资源就绪与单聊已读 |

群主注销前需要先转让或解散名下的活跃群。新设备可以拉取最近 365 天的在线历史，服务端归档保留更早的数据，供有权限的资源查验等服务端操作使用。

## 系统架构

![系统拓扑，Qt 客户端通过网关、聊天和资源三条通道接入，后端使用 gRPC、MySQL 和 Redis](docs/assets/architecture.png)

| 进程 | 主入口 | 职责 |
| --- | --- | --- |
| **GateServer** | HTTP / HTTPS | 校验账号和验证码，请求聊天路由，处理改密、注销和健康检查。 [服务设计](docs/07-gate-server.md) |
| **StatusServer** | 内部 gRPC | 签发令牌，登记聊天实例，按负载选路，管理在线租约和连接接管。 [服务设计](docs/08-status-server.md) |
| **ChatServer** | 客户端 TCP、内部 gRPC | 登录长连接，管理好友和群，写入消息，跨实例转发并提供历史同步。 [服务设计](docs/09-chat-server.md) |
| **VerifyServer** | 内部 gRPC | 生成和缓存邮件验证码，经 SMTP over TLS 投递。 [服务设计](docs/10-verify-server.md) |
| **ResourceServer** | 独立 TCP | 处理头像和附件分片、断点续传、下载授权、配额和文件回收。 [服务设计](docs/11-resource-server.md) |

### 几条重要的设计路径

- **令牌与在线路由**各有生命周期。网关登录取得令牌和地址，聊天连接登录时再分配租约。连接标识与世代号共同约束续租和释放，让同一账号改连其他实例时能安全接管。
- **消息提交与实时投递**分别处理。发送回执对应已提交的数据。实时推送可以走本机连接或跨实例 gRPC，接收端离线时由历史同步补齐。
- **消息序号与变更序号**服务于不同的同步请求。消息序号定位时间线，变更序号让客户端补齐已知消息的撤回和附件就绪状态。
- **传输与访问权限**在资源通道处理。聊天服务先登记消息，资源服务分片写入并确认就绪。重新下载时检查会话成员关系和消息状态。
- **持久数据与短期状态**分别放在 MySQL 和 Redis。客户端的 SQLite 用于当前设备的本地展示和检索，实际业务权限由服务端检查。

全局调用链、线程边界和失败恢复见 [系统架构](docs/01-architecture.md)，数据表和 Redis 键见 [数据模型](docs/04-data-model.md)。

## 快速开始

### 本地开发

准备 Qt 6.8、CMake 3.27+、Ninja、vcpkg、MySQL 和 Redis。创建专用测试库后，可从 `backup/yunjian_clean.sql` 导入只带测试账号的初始状态，或用 `backup/yunjian.sql` 查看已有会话和消息的联调状态。

以下为 Apple Silicon Mac 的构建入口，使用仓库根目录，先将环境变量指向本机安装路径。

```sh
export VCPKG_ROOT="$HOME/vcpkg"
export QT_ROOT="$HOME/Qt/6.8.3/macos"

(cd server && cmake --preset macos-clang && cmake --build --preset macos-clang)
(cd client && cmake --preset macos-clang && cmake --build --preset macos-clang)
```

填好各服务的 `config.ini`，启动后端后访问 `http://127.0.0.1:8080/healthz`。客户端可在 Qt Creator 中打开 `client/CMakeLists.txt`，也可运行 `client/build/macos-clang/bin/yunjian.app`。工具链、环境变量和各平台的构建步骤见 [构建与本地运行](docs/02-build.md)。

### 服务器部署

从仓库根目录构建 Linux amd64 镜像。镜像里预装 vcpkg 依赖，运行主机不需要访问 GitHub 或 Docker Hub；构建环境需要能访问这两个站点，也可以在别处构建后导入。

```sh
docker build --platform linux/amd64 \
  -f server/deploy/docker/Dockerfile \
  -t yunjian-server:amd64 server
```

主机上放入 `docker-compose.yml`、`mysql.cnf`、`.env`、证书和三个镜像后 `docker compose up -d`。首次启动会拉取源码、初始化数据库并编译。日常更新在容器里 `update.sh` 拉取编译，重启业务容器生效，MySQL 与 Redis 各自独立不受影响。 [部署、更新与备份](docs/12-deployment.md)

## 代码地图

| 位置 | 从这里读什么 |
| --- | --- |
| [client/qml/](client/qml/) · [client/bridge/](client/bridge/) | Qt Quick 页面、主题、交互动作和列表模型 |
| [client/core/](client/core/) · [client/network/](client/network/) | 账号会话、消息历史、SQLite、HTTP 和两条 TCP 通道 |
| [server/services/](server/services/) | 五类服务各自的构建入口、配置和业务实现 |
| [server/common/](server/common/) · [server/proto/](server/proto/) | 公共帧约定、连接池、日志、TLS 和 gRPC 定义 |
| [server/deploy/docker/](server/deploy/docker/) · [backup/](backup/) | 镜像、启动脚本、配置模板和 SQL 快照 |
| [client/tests/](client/tests/) · [server/tests/](server/tests/) | 本地数据与时间线测试，以及客户端协议联调 |

## 构建与验证路径

| 用途 | 平台与工具 | 产物或验证 |
| --- | --- | --- |
| 桌面端开发 | macOS 上的 Qt 6.8 / AppleClang，Windows 上的 Qt 6.8 / MinGW | Qt Quick 应用、原生窗口和本地 SQLite |
| 服务端开发 | AppleClang、MSVC 或 GCC，依赖由 vcpkg 解析 | 五个服务目标，聊天实例由各自的 INI 部署 |
| 协议联调 | 专用 MySQL 与 Redis，运行本地的完整服务栈 | CTest 驱动真实网关、聊天与资源连接 |
| 单机部署 | Linux amd64、Docker Compose | 一套服务、数据库和资源卷，支持源码拉取更新 |

测试分为桌面端的本地库与时间线用例、后端单元测试，以及聊天、群聊、资源的协议集成测试。常规开发可以先跑前两类，用到登录路由、上传和历史同步时再连接隔离服务栈。 [测试与验收](docs/14-testing.md)

## 阅读一条完整链路

第一次读项目，可以从 [01 系统架构](docs/01-architecture.md) 的登录流程进入，再顺着 [03 协议参考](docs/03-protocol.md) 找聊天编号。要理解一条消息如何同时进入桌面端时间线、MySQL、另一台聊天实例和接收方缓存，可以对照 [06 客户端设计](docs/06-client.md)、[09 聊天服务](docs/09-chat-server.md) 和 [04 数据模型](docs/04-data-model.md)。

## 技术文档

| 阅读目的 | 文档 |
| --- | --- |
| **第一次接触项目** | [00 项目导览](docs/00-tour.md) · [01 系统架构](docs/01-architecture.md) · [02 构建与本地运行](docs/02-build.md) |
| **查接口与数据** | [03 协议](docs/03-protocol.md) · [04 数据模型](docs/04-data-model.md) · [05 配置参考](docs/05-configuration.md) |
| **开发桌面端** | [06 客户端设计](docs/06-client.md) |
| **开发服务端** | [07 网关](docs/07-gate-server.md) · [08 状态与选路](docs/08-status-server.md) · [09 聊天](docs/09-chat-server.md) · [10 邮件验证](docs/10-verify-server.md) · [11 资源](docs/11-resource-server.md) |
| **部署、验证与排查** | [12 部署](docs/12-deployment.md) · [13 安全](docs/13-security.md) · [14 测试](docs/14-testing.md) · [15 故障排查](docs/15-troubleshooting.md) · [16 运行边界](docs/16-limitations.md) |

[完整文档索引](docs/README.md)

## 许可

云笺采用 [GNU General Public License v3](LICENSE)。
