#!/bin/bash

# 渲染各服务的 config.ini 并启动 6 个进程。任一进程退出即整体退出，交给 compose 重启策略处理。
# 服务按当前工作目录读配置，所以每个进程都进入自己的产物目录启动。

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
export DOWNLOAD_KIBPS="${DOWNLOAD_KIBPS:-200}"

# 证书两个文件都挂进来才启用 HTTPS；只挂了一个就当没配，免得网关直接起不来
CERT_DIR=/etc/yunjian/certs
if [ -f "${CERT_DIR}/fullchain.pem" ] && [ -f "${CERT_DIR}/privkey.pem" ]; then
    export TLS_CERT="${CERT_DIR}/fullchain.pem"
    export TLS_KEY="${CERT_DIR}/privkey.pem"
elif [ "${TLS_REQUIRED:-1}" = 1 ]; then
    echo "[start] 缺少证书或私钥：${CERT_DIR}" >&2
    exit 1
else
    export TLS_CERT=""
    export TLS_KEY=""
fi

BIN=/workspace/server/build/linux-docker/bin
TPL=/opt/yunjian/config-templates
LOG=/var/log/yunjian

render() {
    local tpl="$1" out="$2" var val key
    install -m 600 "$tpl" "$out"
    for var in PUBLIC_HOST GATE_PORT TLS_CERT TLS_KEY DOWNLOAD_KIBPS \
               MYSQL_HOST MYSQL_PORT MYSQL_APP_PASSWORD \
               REDIS_HOST REDIS_PORT REDIS_PASSWORD \
               EMAIL_HOST EMAIL_PORT EMAIL_USER EMAIL_PASS EMAIL_FROM; do
        key="__${var}__"
        val="${!var:-}"
        # 转义口令里的特殊字符，避免破坏 sed 的替换表达式
        val=${val//\\/\\\\}
        val=${val//&/\\&}
        val=${val//|/\\|}
        sed -i "s|${key}|${val}|g" "$out"
    done
}

if [ ! -d "${BIN}" ]; then
    echo "[start] 错误：未找到 ${BIN}，请先编译" >&2
    exit 1
fi
mkdir -p "${LOG}"
if [ -z "${EMAIL_PASS}" ]; then
    echo "[start] 警告：未配置 EMAIL_PASS，注册时的验证码邮件会发送失败"
fi
if [ -n "${TLS_CERT}" ]; then
    echo "[start] 传输加密：HTTPS 网关(${GATE_PORT}) + 聊天(8090/8091) + 资源(9090)，证书 ${TLS_CERT}"
else
    echo "[start] 传输加密：未启用（没有 ${CERT_DIR}/fullchain.pem），网关与两条 TCP 通道都是明文"
fi

start_service() {
    local dir="$1" exe="$2" tpl="$3"
    if [ ! -x "${BIN}/${dir}/${exe}" ]; then
        echo "[start] 缺少程序 ${dir}/${exe}" >&2
        return 1
    fi
    render "${TPL}/${tpl}" "${BIN}/${dir}/config.ini"
    ( cd "${BIN}/${dir}" && exec "./${exe}" ) >> "${LOG}/${dir}.log" 2>&1 &
    local pid=$!
    pids+=("$pid")
    sleep 1
    kill -0 "$pid"
}

pids=()
stop_services() {
    if ((${#pids[@]} == 0)); then
        return 0
    fi
    echo "[start] 停止服务进程"
    kill "${pids[@]}" 2>/dev/null || true
    local _ pid alive
    for _ in $(seq 1 20); do
        alive=0
        for pid in "${pids[@]}"; do
            kill -0 "$pid" 2>/dev/null && alive=1
        done
        [ "${alive}" = 0 ] && return 0
        sleep 0.5
    done
    kill -9 "${pids[@]}" 2>/dev/null || true
}
trap stop_services EXIT
trap 'exit 0' TERM INT

start_service StatusServer   StatusServer   StatusServer/config.ini.example
start_service VerifyServer   VerifyServer   VerifyServer/config.ini.example
start_service ResourceServer ResourceServer ResourceServer/config.ini.example
start_service ChatServer     ChatServer     ChatServer/config.ini.example
start_service ChatServer2    ChatServer     ChatServer2/config.ini.example
start_service GateServer     GateServer     GateServer/config.ini.example

echo "[start] 监听端口："
ss -lntp 2>/dev/null | grep -E ":${GATE_PORT}\b|8090|8091|9090|50051|50052|50055|50056" || true
echo "[start] 服务日志：${LOG}（宿主机 ./logs）"

wait -n
exit 1
