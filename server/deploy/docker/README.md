# 云笺服务端 · Docker

本目录包含单机部署所用的 Dockerfile、Compose 配置、服务模板和启动脚本。适用平台为 Linux amd64。

从仓库根目录构建镜像。

```sh
docker build --platform linux/amd64 \
  -f server/deploy/docker/Dockerfile \
  -t yunjian-server:amd64 server
```

进入本目录，将 [`.env.example`](.env.example) 复制为 `.env` 并填写配置。公开部署时，先准备 `certs/fullchain.pem` 与 `certs/privkey.pem`。

```sh
docker compose config --quiet
docker compose up -d
docker compose logs -f yunjian
```

端口、测试数据选项、证书、更新和备份流程统一见 [Docker 部署手册](../../../docs/12-deployment.md)。各服务配置见 [配置参考](../../../docs/05-configuration.md)。
