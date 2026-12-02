# 12 · Docker 部署

部署目标是一台 Linux amd64 主机。仓库的 Compose 服务 `yunjian` 在一个容器内运行后端、MySQL 和 Redis。数据库、资源文件和运行用的代码目录分别挂载在三个卷上。

## 1. 构建镜像

从仓库根目录执行。构建会安装 vcpkg 依赖并编译服务校验，首次构建需要访问依赖源。也可以在可联网的 amd64 构建机上准备同名镜像，再转移到运行主机。

```sh
docker build --platform linux/amd64 \
  -f server/deploy/docker/Dockerfile \
  -t yunjian-server:amd64 server
```

## 2. 填写运行配置

```sh
cd server/deploy/docker
cp .env.example .env
mkdir -p certs
```

- 在 `.env` 中分别设置 MySQL 管理员、应用账号和 Redis 口令，填入 `PUBLIC_HOST` 和 SMTP 参数。公开访问时保留 `TLS_REQUIRED=1`，将证书链和私钥放到 `certs/fullchain.pem`、`certs/privkey.pem`。
- 用 `YUNJIAN_REPO` 和 `YUNJIAN_BRANCH` 指定部署的仓库和分支。首次启动时容器在 `workspace` 卷中克隆源码，编译后从该卷启动。模板和脚本随镜像构建。
- `SEED_DEMO=0` 时，空库首次启动只导入表结构。`SEED_DEMO=1` 会导入 [联调快照](../backup/yunjian.sql) 中的账号和消息，适用于隔离测试环境。已有数据库的表和数据会在重启时保留。
- 本机临时联调可以用 `PUBLIC_HOST=127.0.0.1`、`GATE_PORT=8080`、`TLS_REQUIRED=0`，同时保持证书目录为空，客户端使用 HTTP 和明文 TCP。宿主机已有 MySQL 占用 3306 时，可以调整 Compose 中 MySQL 的宿主机端口。

## 3. 启动和验证

以下命令均在 `server/deploy/docker/` 执行。启动脚本会先准备数据库和运行配置，再依次启动后端进程。

```sh
docker compose config --quiet
docker compose up -d
docker compose logs -f yunjian
```

| 宿主机端口 | 客户端用途 |
| --- | --- |
| `GATE_PORT`，证书示例为 8443 | 登录、注册、重置密码、注销与健康检查 |
| 8090、8091 | 两个聊天实例的 TCP 入口 |
| 9090 | 头像、图片、视频和文件的 TCP 传输 |

MySQL 的 3306 只映射到宿主机回环地址。Redis 和内部 gRPC 由容器中的进程访问，Compose 没有发布这些端口。

```sh
curl -fsS "https://<服务域名>:8443/healthz"
docker compose exec yunjian ls /var/log/yunjian
```

用实际域名和端口替换示例。本机无证书的探活地址为 `http://127.0.0.1:8080/healthz`。健康检查覆盖 MySQL 和 Redis。完整部署验证还需用两个桌面账号双向收发消息与附件。

## 更新与停机

普通业务代码更新可在运行容器内先拉取和构建，通过后再重启切换。首次部署时的仓库地址作为 `origin` 保存在 `workspace` 卷中。

```sh
docker compose exec yunjian /opt/yunjian/scripts/update.sh
docker compose restart yunjian
docker compose logs --tail 100 yunjian
```

更新脚本对当前工作树执行快进合并。若改动涉及镜像依赖、启动脚本或服务配置模板，重新构建镜像后执行 `docker compose up -d --force-recreate`。只修改 `.env` 时，执行 `docker compose up -d` 应用新的容器环境。

`docker compose down` 停止并移除容器，保留命名卷。`docker compose down -v` 还会删除数据库、资源和代码卷，适用于要彻底清理的测试环境。

## 备份

在受保护的位置同时导出 MySQL 和资源文件。有持续业务写入时，在维护窗口完成两份备份，以保持附件引用和文件一致。命令仍在 Compose 目录运行，或用 `-f` 指定 Compose 文件。

```sh
umask 077
docker compose exec -T yunjian sh -c \
  'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysqldump -uroot --single-transaction --no-tablespaces yunjian' \
  > yunjian-backup.sql
docker compose exec -T yunjian tar -C /var/lib/yunjian -czf - storage \
  > yunjian-resources.tar.gz
```

故障处置见 [故障排查](15-troubleshooting.md)，完整变量见 [配置参考](05-configuration.md)。

## 容器内部的启动顺序

| 阶段 | 入口 | 结果 |
| --- | --- | --- |
| 准备缓存和源码 | [entrypoint.sh](../server/deploy/docker/scripts/entrypoint.sh) · [prepare_code.sh](../server/deploy/docker/scripts/prepare_code.sh) | 启动 Redis，首次克隆源码或按配置更新工作树 |
| 准备数据库 | [init_db.sh](../server/deploy/docker/scripts/init_db.sh) | 初始化 MySQL 和应用账号，检查表结构，只在库内没有表时导入初始化 SQL |
| 编译业务程序 | [build.sh](../server/deploy/docker/scripts/build.sh) | 使用镜像内的依赖与 ccache，按 `BUILD_JOBS` 构建，产物写入工作卷 |
| 渲染配置与启动 | [start_stack.sh](../server/deploy/docker/scripts/start_stack.sh) | 启动 Status、Verify、Resource、两个 Chat 实例和 Gate，持续监视服务进程 |

引导日志在 `docker compose logs yunjian`。后端按当前工作目录读配置，进程在自己的产物目录启动。任一被监视进程退出后，启动脚本结束，Compose 的重启策略决定容器是否重新启动。

### 需要持久化的路径

| 资源 | 容器路径 | 作用 |
| --- | --- | --- |
| `mysql-data` | `/var/lib/mysql` | MySQL 数据文件 |
| `resource-data` | `/var/lib/yunjian/storage` | 附件正式文件和上传临时文件 |
| `workspace` | `/workspace` | 拉取的仓库、构建缓存和运行产物 |
| `./certs` 挂载 | `/etc/yunjian/certs` | 证书链和私钥，只读挂载 |
| 进程日志目录 | `/var/log/yunjian` | 服务标准输出，查看时注意容器自身生命周期 |

### 更新前后检查

更新前确认来源分支、可用磁盘空间及数据库和资源的备份。普通代码更新与构建产物由工作卷承载，镜像中的依赖、启动脚本和模板随镜像替换。切换后检查网关、聊天实例登记、桌面端双向收发和文件下载。涉及表结构时，在独立测试库导入快照并运行集成测试后再更新部署环境。

恢复前先用空环境验证备份可读，保持 MySQL 与资源文件使用同一恢复点。数据库恢复后启动服务，并测试历史里的旧附件、账号登录和新消息写入。默认 Compose 栈里的 Redis 用于在线与短期状态，恢复后连接和令牌需要按当时的实际状态重新建立。

## 一次部署验收

1. 用客户端配置实际网关域名和端口，打开对应的 TCP TLS 设置。
2. 先请求 `/healthz`，再分别让两位用户登录，检查网关选出的聊天地址从客户端可达。
3. 两端发送文本和一个测试附件，通过回复、读状态和下载结果确认聊天、路由和资源通道都正常工作。
4. 查看 StatusServer 的实例记录和服务日志，确认预期的聊天实例已经注册。检查存储卷余量和实际的公网带宽。
