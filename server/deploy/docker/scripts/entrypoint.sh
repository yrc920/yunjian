#!/bin/bash

# 容器入口按依赖顺序准备本地环境，最后把服务进程的等待和退出交给启动脚本。

# 容器入口：启动 Redis -> 准备代码 -> 初始化数据库 -> 编译 -> 启动服务
#
# 可用环境变量：
#   PUBLIC_HOST   客户端实际访问本服务的地址
#   EMAIL_*       验证码邮件的发送账号，逐项替换 VerifyServer 模板里的占位符
#   YUNJIAN_REPO     代码仓库地址
#   YUNJIAN_BRANCH   代码分支（默认 main）
#   AUTO_PULL     启动时是否拉取最新代码，1=拉，0=不拉
#   SKIP_BUILD    是否跳过编译，1=跳过，直接用现有产物启动
set -euo pipefail

export PUBLIC_HOST="${PUBLIC_HOST:-127.0.0.1}"
export EMAIL_HOST="${EMAIL_HOST:-smtp.qq.com}"
export EMAIL_PORT="${EMAIL_PORT:-465}"
export EMAIL_USER="${EMAIL_USER:-}"
export EMAIL_PASS="${EMAIL_PASS:-}"
export EMAIL_FROM="${EMAIL_FROM:-${EMAIL_USER}}"
export YUNJIAN_REPO="${YUNJIAN_REPO:-https://gitee.com/shishangyiwugu/yunjian.git}"
export YUNJIAN_BRANCH="${YUNJIAN_BRANCH:-main}"
export AUTO_PULL="${AUTO_PULL:-0}"
export SKIP_BUILD="${SKIP_BUILD:-0}"

SCRIPT_DIR=/opt/yunjian/scripts

echo "============================================================"
echo " YunJian 后端启动"
echo "   对外地址  : ${PUBLIC_HOST}"
echo "   代码分支  : ${YUNJIAN_BRANCH}"
echo "   自动拉代码: ${AUTO_PULL}"
echo "============================================================"

: "${REDIS_PASSWORD:?配置 Redis 密码}"
if ! REDISCLI_AUTH="$REDIS_PASSWORD" redis-cli -p 6380 ping >/dev/null 2>&1; then
    redis-server --bind 127.0.0.1 --port 6380 --requirepass "$REDIS_PASSWORD" --daemonize yes \
                 --dir /var/lib/redis --appendonly no
fi

echo "[entrypoint] 1/4 准备代码"
bash "${SCRIPT_DIR}/prepare_code.sh"

echo "[entrypoint] 2/4 初始化数据库"
bash "${SCRIPT_DIR}/init_db.sh"

source_version=$(git -C /workspace rev-parse HEAD)
stamp=/workspace/server/build/linux-docker/.built-commit
if [ "${SKIP_BUILD}" = "1" ] || { [ -f "$stamp" ] && [ "$(cat "$stamp")" = "$source_version" ]; }; then
    echo "[entrypoint] 3/4 跳过编译（SKIP_BUILD=1）"
else
    echo "[entrypoint] 3/4 编译"
    bash "${SCRIPT_DIR}/build.sh"
fi

echo "[entrypoint] 4/4 启动服务"
exec bash "${SCRIPT_DIR}/start_stack.sh"
