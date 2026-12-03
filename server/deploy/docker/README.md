# 云笺服务端 · Docker

本目录包含单机部署所用的 Dockerfile、Compose 配置、服务配置模板与容器内脚本，适用平台为 Linux amd64。

Compose 启动三个容器：`yunjian`（五类后端进程）、`mysql`、`redis`。镜像可以在运行主机上构建，也可以在别处构建后导入。

## 构建

构建环境需要访问 GitHub（vcpkg 依赖源码）与 Docker Hub（基础镜像）。

```sh
docker build --platform linux/amd64 \
  -f server/deploy/docker/Dockerfile \
  -t yunjian-server:amd64 server
docker pull --platform linux/amd64 mysql:8.0
docker pull --platform linux/amd64 redis:7-alpine
```

网络受限时用 `--build-arg PROXY=http://<地址>:<端口>` 指定构建期代理，只作用于构建阶段。

## 运行

主机上需要编排文件、`mysql.cnf`、`.env` 与证书；启动脚本和配置模板随镜像提供。

```sh
mkdir -p ~/yunjian/certs ~/yunjian/logs
# 放入 docker-compose.yml、mysql.cnf、.env、certs/fullchain.pem、certs/privkey.pem
cd ~/yunjian && docker compose up -d && docker compose logs -f yunjian
```

构建环境与主机不是同一台时，用 `docker save` 导出三个镜像，在主机上 `docker load` 导入，见部署手册。

## 文件

| 文件 | 作用 |
| --- | --- |
| `Dockerfile` | 编译工具链、vcpkg 依赖、MySQL 客户端与容器内脚本 |
| `docker-compose.yml` | 三个容器、卷、端口、健康检查与日志上限 |
| `mysql.cnf` | 挂载到 MySQL 容器，内存、连接数与认证插件 |
| `.env.example` | 运行配置模板，复制为 `.env` 后填写 |
| `config-templates/` | 各服务的 `config.ini` 模板，启动时按环境变量渲染 |
| `scripts/entrypoint.sh` | 容器入口：拉代码 → 建库 → 编译 → 启动 |
| `scripts/init_db.sh` | 建库、应用账号、表结构与增量迁移 |
| `scripts/build.sh` | 编译业务程序并记录产物对应提交 |
| `scripts/start_stack.sh` | 渲染配置、启动六个进程、退出时收尾 |
| `scripts/update.sh` | 拉取分支最新代码并编译 |

部署、更新、证书与备份流程见 [Docker 部署手册](../../../docs/12-deployment.md)；各服务配置见 [配置参考](../../../docs/05-configuration.md)。
