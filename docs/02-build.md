# 02 · 本地运行

用预设构建时，两端都需要 CMake 3.27 或更新版本。桌面端使用 Qt 6.8，包含 Qt Quick、Quick Controls、Quick Dialogs 和 Multimedia，运行测试时还需要 Qt Test。加密 SQLite 和 QWindowKit 随仓库编译。服务端依赖通过 [vcpkg 清单](../server/vcpkg.json) 安装，本地可复用 Docker 中已有的 MySQL 和 Redis。

## 1. 准备数据库

新建一个专用数据库，然后从仓库根目录导入快照。以下示例使用数据库管理员执行，由客户端提示输入密码。

```sh
mysql -h 127.0.0.1 -P 3306 -u root -p -e \
  'CREATE DATABASE yunjian_dev DEFAULT CHARACTER SET utf8mb4'
mysql -h 127.0.0.1 -P 3306 -u root -p yunjian_dev < backup/yunjian_clean.sql
```

两个快照都会先删表再建表。用 [`yunjian_clean.sql`](../backup/yunjian_clean.sql) 从少量测试账号开始，用 [`yunjian.sql`](../backup/yunjian.sql) 查看已有好友、群和消息的状态。给运行服务的 MySQL 账号授予该库的 `SELECT`、`INSERT`、`UPDATE`、`DELETE` 权限。Redis 预先配置好密码。

## 2. 构建并启动后端

以下以 Apple Silicon Mac 的 Debug 预设为例。在仓库根目录运行，先把 vcpkg 路径改为本机实际位置。

```sh
export VCPKG_ROOT="$HOME/vcpkg"
cd server
cmake --preset macos-clang
cmake --build --preset macos-clang
```

服务从各自的工作目录读取 `config.ini`。首次构建会用示例准备配置。按 [配置参考](05-configuration.md) 核对 `server/build/macos-clang/bin` 各目录内的配置，填入数据库和 Redis 的连接信息，将 `[Mysql] Schema` 指向刚导入的库。收验证码时还需要配置 VerifyServer 的 SMTP 账号。每个实例在独立的终端启动，下面的命令均从仓库根目录执行。启动 ChatServer 后，等其注册成功再登录。

```sh
(cd server/build/macos-clang/bin/StatusServer && ./StatusServer)
(cd server/build/macos-clang/bin/VerifyServer && ./VerifyServer)
(cd server/build/macos-clang/bin/ResourceServer && ./ResourceServer)
(cd server/build/macos-clang/bin/ChatServer && ./ChatServer)
(cd server/build/macos-clang/bin/ChatServer2 && ./ChatServer)
(cd server/build/macos-clang/bin/GateServer && ./GateServer)
```

在另一个终端确认网关的数据库和缓存连通。

```sh
curl -fsS http://127.0.0.1:8080/healthz
```

成功时，响应中 `status` 为 `ok`，`mysql` 和 `redis` 为 `true`。登录和附件还分别依赖 ChatServer 和 ResourceServer。

## 3. 构建并启动桌面端

Qt Creator 可以直接打开 [客户端 CMakeLists.txt](../client/CMakeLists.txt)，选用本机的 Qt 6.8.3 Kit。macOS 和 Windows 使用 QWindowKit，需要该 Kit 的 Qt Core、Gui 和 Quick 私有头文件。首次升级时使用新的构建目录，避免复用旧 Kit 的 CMake 缓存。

```sh
export QT_ROOT="$HOME/Qt/6.8.3/macos"
cd client
cmake --preset macos-clang -B build/macos-qt68 -DQt6_DIR="$QT_ROOT/lib/cmake/Qt6"
cmake --build build/macos-qt68
open build/macos-qt68/bin/yunjian.app
```

本机的默认网关是 `http://127.0.0.1:8080`。修改网关时，在 `client/` 中把 `config.ini.example` 复制为 `config.ini` 后填写。macOS 的产物配置位于应用包的 `Contents/Resources/config.ini`，Windows 的配置位于可执行文件旁。完成构建后，可以注册测试账号，或用已有的测试账号登录。

macOS 的默认部署目标为 12.0。旧 Qt 6.8.3 安装包可能会向应用传递 `AGL` 链接项，配置会先验证当前 SDK 能否链接 AGL，再决定是否移除该项。发布时从新的 Release 目录生成应用包，并用同一个 Kit 的 `macdeployqt` 收齐 Qt、QML 和 FFmpeg 依赖。

```sh
cmake --preset macos-clang-release -B build/macos-qt68-release -DQt6_DIR="$QT_ROOT/lib/cmake/Qt6"
cmake --build build/macos-qt68-release
app=build/macos-qt68-release/bin/yunjian.app
"$QT_ROOT/bin/macdeployqt" "$app" -qmldir=qml -appstore-compliant
```

如果部署工具复制了 Mimer SQL 插件并提示缺少 `libmimerapi`，签名前从应用包的 `Contents/PlugIns/sqldrivers/` 移除 `libqsqlmimer.dylib`。本地缓存使用已链接进应用的加密 SQLite。签名前同时核对包内的网关和 TLS 配置，并在打包完成后检查多媒体插件及其依赖。[Qt macOS 部署](https://doc.qt.io/qt-6.8/macos-deployment.html)

## 各平台预设

| 组件 | 平台 | 配置预设 | 构建预设 |
| --- | --- | --- | --- |
| 服务端 | Apple Silicon macOS · AppleClang、Ninja | `macos-clang` / `macos-clang-release` | 同配置预设 |
| 服务端 | Linux x64 · GCC、Ninja | `linux-gcc` / `linux-gcc-release` | 同配置预设 |
| 服务端 | Windows x64 · Visual Studio 2026、MSVC | `windows-msvc` | `windows-msvc-debug` / `windows-msvc-release` |
| 桌面端 | macOS · AppleClang、Ninja | `macos-clang` / `macos-clang-release` | 同配置预设 |
| 桌面端 | Windows x64 · Qt 套件的 MinGW、Ninja | `windows-mingw` / `windows-mingw-release` | 同配置预设 |

Windows 桌面端通过命令行构建时，在当前 PowerShell 会话将 `QT_ROOT` 指向 Qt 6.8.3 的 `mingw_64` 目录，将 `QT_MINGW_ROOT` 指向配套的 `Tools\mingw1310_64`，也就是 MinGW-w64 13.1。Windows 服务端使用 `VCPKG_ROOT`，多配置产物在对应服务目录的 `Debug/` 或 `Release/` 中。[Qt 6.8 Windows 工具链](https://doc.qt.io/qt-6.8/windows.html)

下一步可参考 [测试与验收](14-testing.md) 或 [Docker 部署](12-deployment.md)。

## 使用本机 Docker 的数据库

若已有 MySQL 和 Redis 容器，可以在宿主机运行后端，仅把数据库相关配置指向已映射的端口。这种方式便于逐个服务在 IDE 下调试。Docker 部署版可以直接运行所有服务，证书、卷与端口映射遵循部署手册。 [Docker 部署](12-deployment.md)

下面的命令适用于 **MySQL 容器已经通过 `MYSQL_ROOT_PASSWORD` 设置管理员口令**的本机测试环境。把 `mysql-dev` 换成实际容器名。命令创建独立库，再通过容器的 MySQL 客户端导入。

```sh
docker exec mysql-dev sh -c \
  'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysql -uroot -e "CREATE DATABASE yunjian_dev DEFAULT CHARACTER SET utf8mb4"'
docker exec -i mysql-dev sh -c \
  'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysql -uroot yunjian_dev' < backup/yunjian_clean.sql
```

宿主机启动的服务需要使用容器映射到宿主机的地址和端口。Redis 容器内是默认端口而宿主机映射是 6380 时，原生服务的 `[Redis] Port` 应填 6380。

## 核对构建产物

| 产物 | 位置或命令 |
| --- | --- |
| 原生服务端 | 单配置在 `server/build/<预设>/bin/<服务目录>/`，MSVC 多配置目标还有配置名子目录 |
| 聊天实例 | `ChatServer/`、`ChatServer2/` 内均运行 ChatServer 可执行文件，实例名与端口由各自 INI 决定 |
| macOS 桌面端 | `client/build/<预设>/bin/yunjian.app`，环境配置在应用包内 |
| Windows 桌面端 | `client/build/<预设>/bin/yunjian.exe`，使用当前 Qt Kit 提供的 `windeployqt` 部署依赖 |
| 测试 | 在相应项目目录用 `ctest --list-presets` 查预设，也可用 `ctest --test-dir <构建目录> -N` 核对已注册用例 |

后台也可以按服务目标构建，例 `cmake --build --preset macos-clang --target ChatServer`。只改了 INI 时，检查运行目录中的副本。新增聊天实例依赖实例配置目录的 `.ini` 文件，还需配套更新 StatusServer 白名单和其他内部调用方。 [配置参考](05-configuration.md)
