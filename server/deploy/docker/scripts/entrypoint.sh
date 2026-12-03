#!/bin/bash

# 容器入口：准备代码 -> 初始化数据库 -> 编译（产物过期时）-> 启动服务。
# MySQL 与 Redis 由同一 compose 项目里的独立容器提供，这里只等端口就绪，不管理它们的进程。

set -euo pipefail

export PUBLIC_HOST="${PUBLIC_HOST:-127.0.0.1}"
export GATE_PORT="${GATE_PORT:-8843}"
export MYSQL_HOST="${MYSQL_HOST:-mysql}"
export MYSQL_PORT="${MYSQL_PORT:-3306}"
export REDIS_HOST="${REDIS_HOST:-redis}"
export REDIS_PORT="${REDIS_PORT:-6380}"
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
WORK=/workspace

echo "============================================================"
echo " YunJian 后端启动"
echo "   对外地址  : ${PUBLIC_HOST}:${GATE_PORT}"
echo "   代码分支  : ${YUNJIAN_BRANCH}（启动时拉取 ${AUTO_PULL}）"
echo "   数据库    : ${MYSQL_HOST}:${MYSQL_PORT}"
echo "   缓存      : ${REDIS_HOST}:${REDIS_PORT}"
echo "============================================================"

wait_tcp() {
    local host="$1" port="$2" name="$3"
    for _ in $(seq 1 60); do
        if (exec 3<>"/dev/tcp/${host}/${port}") 2>/dev/null; then
            exec 3<&-
            return 0
        fi
        sleep 1
    done
    echo "[entrypoint] 等待 ${name} (${host}:${port}) 超时" >&2
    return 1
}

echo "[entrypoint] 1/4 准备代码"
if [ ! -d "${WORK}/.git" ]; then
    mkdir -p "${WORK}"
    echo "[code] 克隆 ${YUNJIAN_REPO}（分支 ${YUNJIAN_BRANCH}）"
    rm -rf "${WORK}/.clone"
    git clone --branch "${YUNJIAN_BRANCH}" --depth 1 "${YUNJIAN_REPO}" "${WORK}/.clone"
    shopt -s dotglob
    mv "${WORK}/.clone"/* "${WORK}/"
    rmdir "${WORK}/.clone"
    shopt -u dotglob
elif [ "${AUTO_PULL}" = "1" ]; then
    echo "[code] 拉取 ${YUNJIAN_BRANCH} 最新代码"
    git -C "${WORK}" fetch --depth 1 origin "${YUNJIAN_BRANCH}"
    # 浅克隆的历史不连续，快进合并会报 unrelated histories，直接对齐到远端提交
    git -C "${WORK}" reset --hard FETCH_HEAD
else
    echo "[code] 沿用工作卷中的现有代码（AUTO_PULL=0）"
fi

if [ ! -f "${WORK}/server/CMakeLists.txt" ]; then
    echo "[code] 错误：${WORK}/server 下没有 CMakeLists.txt" >&2
    exit 1
fi
echo "[code] 当前提交 $(git -C "${WORK}" rev-parse --short HEAD 2>/dev/null || echo unknown)"

echo "[entrypoint] 2/4 等待数据库与缓存，准备库结构"
wait_tcp "${MYSQL_HOST}" "${MYSQL_PORT}" MySQL
wait_tcp "${REDIS_HOST}" "${REDIS_PORT}" Redis
bash "${SCRIPT_DIR}/init_db.sh"

source_version=$(git -C "${WORK}" rev-parse HEAD)
stamp="${WORK}/server/build/linux-docker/.built-commit"
if [ "${SKIP_BUILD}" = "1" ] || { [ -f "${stamp}" ] && [ "$(cat "${stamp}")" = "${source_version}" ]; }; then
    echo "[entrypoint] 3/4 跳过编译（产物对应当前提交）"
else
    echo "[entrypoint] 3/4 编译"
    bash "${SCRIPT_DIR}/build.sh"
fi

echo "[entrypoint] 4/4 启动服务"
exec bash "${SCRIPT_DIR}/start_stack.sh"
