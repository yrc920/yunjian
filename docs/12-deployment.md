# 12 · Docker 部署

部署目标是 Linux amd64 主机。Compose 项目由三个容器组成：`yunjian` 运行五类后端进程，`mysql` 与 `redis` 各自独立，可以分别重启和备份。

镜像可以在运行主机上构建，也可以在别处构建后导入。运行主机只需要 Docker 与导入好的镜像，不需要访问 GitHub 或 Docker Hub。

## 1. 容器与端口

| 容器 | 镜像 | 数据卷 | 宿主机端口 |
| --- | --- | --- | --- |
| `yunjian` | `yunjian-server:amd64` | `workspace`（源码与构建产物）、`resource-data`（附件） | `GATE_PORT`、8090、8091、9090 |
| `yunjian-mysql` | `mysql:8.0` | `mysql-data` | `127.0.0.1:3306` |
| `yunjian-redis` | `redis:7-alpine` | `redis-data` | `127.0.0.1:6380` |

| 宿主机端口 | 客户端用途 |
| --- | --- |
| `GATE_PORT`，示例 8843 | 登录、注册、重置密码、注销与健康检查（HTTP/HTTPS 由证书决定） |
| 8090、8091 | 两个聊天实例的 TCP/TLS 入口 |
| 9090 | 头像、图片、视频和文件的 TCP/TLS 传输 |
| `127.0.0.1:3306` | MySQL，只绑回环，远程管理走 SSH 隧道 |
| `127.0.0.1:6380` | Redis，只绑回环，远程管理走 SSH 隧道 |

Redis、gRPC（50051、50052、50055、50056）只在 compose 网络内通信，不对外发布。

## 2. 构建镜像

构建环境需要访问 GitHub（vcpkg 依赖源码）与 Docker Hub（基础镜像）。运行主机具备这些网络条件时可以直接在主机上构建；不具备时在任意 amd64 或支持交叉构建的机器上构建，再按下一节导入。

```sh
docker build --platform linux/amd64 \
  -f server/deploy/docker/Dockerfile \
  -t yunjian-server:amd64 server
```

构建过程会安装 vcpkg 依赖并把项目编译一遍预热 ccache，首次耗时较长。`PROXY` 构建参数用于网络受限的场景，只作用于构建阶段，不会进入镜像：

```sh
docker build --platform linux/amd64 \
  --build-arg PROXY=http://<代理地址>:<端口> \
  -f server/deploy/docker/Dockerfile \
  -t yunjian-server:amd64 server
```

在 arm64 机器上构建 amd64 镜像需要模拟执行，可通过 `--build-arg VCPKG_MAX_CONCURRENCY=2` 降低并发避免内存不足。

另外两个镜像直接取用：

```sh
docker pull --platform linux/amd64 mysql:8.0
docker pull --platform linux/amd64 redis:7-alpine
```

第三方依赖版本由 [vcpkg.json](../server/vcpkg.json) 的 baseline 锁定，容器启动时只编译项目自身代码，不访问依赖源。

## 3. 导出与导入

构建环境与运行主机不是同一台时：

```sh
docker save yunjian-server:amd64 mysql:8.0 redis:7-alpine | gzip -1 > yunjian-images.tar.gz
scp yunjian-images.tar.gz <user>@<host>:/tmp/
ssh <user>@<host> 'gunzip -c /tmp/yunjian-images.tar.gz | docker load && rm /tmp/yunjian-images.tar.gz'
```

compose 中三个服务都设置了 `pull_policy: never`：镜像缺失时直接报错，不会阻塞在无法访问的镜像仓库上。

## 4. 准备运行目录

主机上只需要编排文件、数据库配置、`.env` 与证书；启动脚本和配置模板已经在镜像里。

```sh
# Debian / Ubuntu 发行版包；其他发行版用对应的 docker 与 compose 包
sudo apt-get update && sudo apt-get install -y docker.io docker-compose-v2
sudo systemctl enable --now docker
sudo usermod -aG docker "$USER"    # 重新登录后免 sudo

mkdir -p ~/yunjian/certs ~/yunjian/logs
```

把 `server/deploy/docker/docker-compose.yml`、`server/deploy/docker/mysql.cnf` 与填好的 `.env` 放进 `~/yunjian`，证书按固定名字放入 `certs/`：

| 文件 | 内容 |
| --- | --- |
| `certs/fullchain.pem` | 站点证书与中间证书，按叶到根的顺序拼接 |
| `certs/privkey.pem` | 对应私钥，权限 600 |

`.env` 需要填 `PUBLIC_HOST`、`GATE_PORT`、三个口令和 SMTP 账号。

网关端口可自由选择。使用 443 时客户端可以省略端口；使用其他端口时客户端必须显式填写，且部分受限网络会拦截非标准端口。客户端严格校验证书域名，不能用 IP 或自签证书绕过。

## 5. 首次启动

```sh
cd ~/yunjian
docker compose config --quiet
docker compose up -d
docker compose logs -f yunjian
```

容器入口依次执行：克隆代码 → 建库与迁移 → 编译（产物对应当前提交时跳过）→ 启动 Status、Verify、Resource、两个 Chat 和 Gate。

首次启动要编译，日志停在 `[entrypoint] 3/4 编译` 属于正常；命中 ccache 时通常一两分钟结束。`docker compose ps` 在编译期间会显示 `health: starting`。

日志分两处：引导过程走 `docker compose logs yunjian`，各服务的运行日志写在宿主机 `~/yunjian/logs/<服务名>.log`。

## 6. 验证

```sh
curl -kfsS "https://127.0.0.1:8843/healthz"    # status 为 ok，mysql 与 redis 为 true
docker compose ps                              # 三个容器均 healthy
docker compose exec yunjian ss -lntp | grep -E '8843|8090|8091|9090'
```

再按 [一次部署验收](#一次部署验收) 用两个真实账号走完登录、互发消息和附件。

## 更新

业务代码更新不需要重建镜像：

```sh
cd ~/yunjian
docker compose exec yunjian /opt/yunjian/scripts/update.sh   # 拉取 main 并编译
docker compose restart yunjian
docker compose logs --tail 50 yunjian
```

更新脚本对 `YUNJIAN_BRANCH` 执行 fetch 后 `reset --hard`，构建目录是未跟踪文件，不受影响。只有改动依赖、启动脚本、配置模板或 Dockerfile 时才需要重新构建镜像并导入。

`docker compose restart` 只重启业务容器，MySQL 与 Redis 不受影响，在线用户重连后恢复。

## 更换证书

在任一能连到主机的机器上执行，脚本会校验证书链、域名、有效期与私钥匹配，再上传替换：

```sh
server/deploy/host/renew-cert.sh <fullchain.pem> <privkey.pem>
```

网关每 60 秒检查一次证书文件，替换完成即生效，不需要重启容器。旧文件保留为 `*.bak.<时间戳>`。

## 日志轮转

容器把各服务标准输出写到宿主机 `~/yunjian/logs`，需要安装一次轮转配置：

```sh
sudo cp server/deploy/host/yunjian-logrotate /etc/logrotate.d/yunjian
sudo logrotate -d /etc/logrotate.d/yunjian
```

各服务自身还有一份轮转文件（`workspace` 卷内 `bin/*/logs`），由程序按 32 MB × 5 份管理。容器标准输出由 compose 的 `logging` 限制为 10 MB × 3 份。

## 备份

数据库与附件要取自同一时间点，有持续写入时在维护窗口做。

```sh
cd ~/yunjian
umask 077
docker compose exec -T mysql sh -c \
  'MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysqldump -uroot --single-transaction --no-tablespaces yunjian' \
  > yunjian-backup.sql
docker compose exec -T yunjian tar -C /var/lib/yunjian -czf - storage \
  > yunjian-resources.tar.gz
```

恢复前先在空环境验证备份可读。恢复数据库后启动服务，检查历史里的旧附件、账号登录和新消息写入。Redis 只存令牌、租约和验证码，恢复后连接与令牌按当时状态重新建立。

## 数据库与缓存隧道

MySQL 与 Redis 都只绑宿主机回环，远程管理用 SSH 隧道：

```sh
ssh -N -L 3307:127.0.0.1:3306 -L 6381:127.0.0.1:6380 <user>@<host>
```

之后在客户端连 `127.0.0.1:3307`（MySQL，账号 root，口令为 `MYSQL_ROOT_PASSWORD`）和 `127.0.0.1:6381`（Redis，口令为 `REDIS_PASSWORD`）。本地已有服务占用同名端口时，把隧道左侧端口换成其他值。

业务进程使用 `yunjian_app` 账号，只有 `SELECT / INSERT / UPDATE / DELETE`；建表、迁移和排查用 root。

## 卷与清理

```sh
docker compose down          # 停止并移除容器，命名卷保留
docker compose down -v       # 连同数据库、附件和代码卷一起删除
```

`workspace` 卷里是代码与构建产物，删除后下次启动会重新克隆和编译；`mysql-data` 与 `resource-data` 是业务数据，删除前必须已备份。

## 一次部署验收

1. 客户端配置实际网关：`scheme=https`、`host` 为证书域名、`port` 与 `GATE_PORT` 一致，并把 `[Network] tls` 设为 `true`。
2. 先请求 `/healthz`，再让两个账号分别登录，确认网关下发的聊天地址从客户端可达。
3. 两端互发文本、图片和附件，检查已读、撤回与下载。
4. 查看 StatusServer 日志确认两个聊天实例都已登记，检查磁盘余量与公网带宽。
