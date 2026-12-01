# Docker 部署入口

这个目录提供 YunJian 后端的单容器部署：镜像内包含编译工具链、MySQL 8、Redis 与全部服务，服务器只需要 Docker。完整的部署、TLS、洗库与升级说明在 [docs/12-deployment.md](../../../docs/12-deployment.md)。

## 目录内容

| 文件 | 作用 |
| --- | --- |
| `Dockerfile` | 构建镜像：工具链、vcpkg 依赖、MySQL、Redis、脚本与配置模板 |
| `docker-compose.yml` | 单容器编排、端口映射、数据卷与证书挂载 |
| `.env.example` | 环境变量模板 |
| `config-templates/` | 六个进程（五个服务）的 `config.ini` 模板，启动时按环境变量渲染 |
| `scripts/` | 取代码、初始化数据库、编译、启动、更新 |
| `mysql.cnf` / `triplets/` | MySQL 经典协议配置与 vcpkg overlay triplet |

## 快速开始

```bash
# 1. 构建镜像（上下文是 server/）
cd server
docker build --platform linux/amd64 -f deploy/docker/Dockerfile -t yunjian-server:amd64 .

# 2. 配置
cd deploy/docker
cp .env.example .env
# 填写域名、三个数据库和缓存密码，再放入 TLS 证书

# 3. 启动
docker compose up -d
docker compose logs -f
```

首次启动会克隆代码、初始化 MySQL、编译服务并启动六个进程。默认创建空库。本地联调可在 `.env` 设置 `TLS_REQUIRED=0`、`GATE_PORT=8080` 和 `SEED_DEMO=1`，首次建库时会导入演示账号。

健康检查：

```bash
curl https://<PUBLIC_HOST>:8443/healthz
```

## 数据与洗库

| 卷 | 内容 |
| --- | --- |
| `mysql-data` | MySQL 数据目录 |
| `workspace` | 拉取的代码与构建产物 |
| `resource-data` | 头像与聊天资源 |

以下命令仅用于可丢弃的测试环境，会删除 MySQL、资源和构建数据。

```bash
docker compose down -v
docker compose up -d
```

本机联调可以用 `backup/yunjian.sql` 洗库，同时保留资源文件。执行前停止客户端写入并确认这是测试库。

```bash
docker exec yunjian bash -c '
  export MYSQL_PWD="$MYSQL_ROOT_PASSWORD"
  mysql -uroot -e "DROP DATABASE yunjian; CREATE DATABASE yunjian DEFAULT CHARACTER SET utf8mb4;" &&
  mysql -uroot yunjian < /workspace/backup/yunjian.sql'
docker compose restart
```

`backup/yunjian.sql` 与 `backup/yunjian_clean.sql` 都包含五个演示账号，好友、会话和消息均为空。两份结构一致。

## TLS

把证书放到本目录的 `certs/`：

| 文件 | 内容 |
| --- | --- |
| `certs/fullchain.pem` | 叶子证书 + 中间 CA 的完整链 |
| `certs/privkey.pem` | 无口令私钥 |

`.env` 设置 `PUBLIC_HOST=域名`、`GATE_PORT=8443`，重启容器即启用 HTTPS 与两条 TCP 通道的 TLS。证书续期覆盖文件后默认 60 秒热加载。

## 更新

```bash
docker exec yunjian /opt/yunjian/scripts/update.sh
docker compose restart yunjian
```

更新脚本只进行快进拉取和编译。编译成功后再执行重启，重启会应用数据库迁移。镜像内的脚本、配置模板或依赖变化时，重新构建镜像并运行 `docker compose up -d --force-recreate yunjian`。持久卷会保留。

默认以 `BUILD_JOBS=1` 编译，并以 `DOWNLOAD_KIBPS=220` 限制附件下载总速率，为 3 Mbps 的连接留出聊天带宽。
单个附件默认最多 100 MiB，由 ResourceServer 配置模板中 `[Storage]` 的 `MaxFileMiB` 控制。

## 端口

| 端口 | 用途 | 公网 |
| --- | --- | --- |
| 8080 / 8443 | GateServer | 是 |
| 8090 / 8091 | ChatServer | 是 |
| 9090 | ResourceServer | 是 |
| 50051–50056 | 服务间 gRPC | 否 |
| 3306 / 6380 | MySQL / Redis，只绑回环 | 否 |

更详细的域名、备案、证书、备份与排障见 [docs/12-deployment.md](../../../docs/12-deployment.md)。
