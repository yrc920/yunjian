#!/bin/bash

# 只准备源码和新产物，进程切换由容器重启完成。

set -euo pipefail

AUTO_PULL=1 bash /opt/yunjian/scripts/prepare_code.sh
bash /opt/yunjian/scripts/build.sh
echo '构建完成。从宿主机运行 docker compose restart yunjian 启动新版本并应用迁移。'
