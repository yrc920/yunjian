#!/bin/bash

# 拉取部署分支的最新代码并编译。服务切换由容器重启完成，不在运行中替换进程。

set -euo pipefail

BRANCH="${YUNJIAN_BRANCH:-main}"
WORK=/workspace

if [ ! -d "${WORK}/.git" ]; then
    echo "[update] 错误：${WORK} 还没有代码，先启动一次容器完成克隆" >&2
    exit 1
fi

echo "[update] 拉取 ${BRANCH}"
git -C "${WORK}" fetch --depth 1 origin "${BRANCH}"
# 浅克隆的历史不连续，用 reset 对齐到远端提交；构建目录是未跟踪文件，不会被动到
git -C "${WORK}" reset --hard FETCH_HEAD
echo "[update] 当前提交 $(git -C "${WORK}" rev-parse --short HEAD)"

bash /opt/yunjian/scripts/build.sh
echo "[update] 构建完成。从宿主机执行 docker compose restart yunjian 应用新版本。"
