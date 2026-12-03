#!/bin/bash

# 校验新证书后替换运行主机上的证书文件，在能访问主机的机器上执行。
# 网关每 SslReloadSeconds 秒检查一次文件变化，替换完成即自动生效，不需要重启容器。
#
#   ./renew-cert.sh <fullchain.pem> <privkey.pem>
#
# 可用环境变量覆盖默认值：
#   YUNJIAN_SERVER       ssh 主机别名或 user@host，默认 server
#   YUNJIAN_REMOTE_DIR   主机上的证书目录，相对家目录，默认 yunjian/certs
#   YUNJIAN_DOMAIN       证书必须匹配的域名，默认 xiguchat.icu

set -euo pipefail

SERVER="${YUNJIAN_SERVER:-server}"
REMOTE_DIR="${YUNJIAN_REMOTE_DIR:-yunjian/certs}"
DOMAIN="${YUNJIAN_DOMAIN:-xiguchat.icu}"

if [ $# -ne 2 ]; then
    echo "用法: $0 <fullchain.pem> <privkey.pem>" >&2
    exit 1
fi

cert="$1"
key="$2"

for f in "$cert" "$key"; do
    [ -f "$f" ] || { echo "找不到文件: $f" >&2; exit 1; }
done

echo "[1/4] 校验证书"
chain_count=$(grep -c "BEGIN CERTIFICATE" "$cert" || true)
if [ "$chain_count" -lt 2 ]; then
    echo "证书链只有 ${chain_count} 张，需要包含中间证书，客户端会因链不完整拒绝连接" >&2
    exit 1
fi

if ! openssl x509 -in "$cert" -noout -checkend 0 >/dev/null 2>&1; then
    echo "证书已过期" >&2
    exit 1
fi

if ! openssl x509 -in "$cert" -noout -text | grep -q "DNS:${DOMAIN}"; then
    echo "证书的 SAN 里没有 ${DOMAIN}，检查是否拿错了域名" >&2
    exit 1
fi

# 公钥一致才说明证书与私钥是同一对
if ! diff -q <(openssl x509 -in "$cert" -noout -pubkey) <(openssl pkey -in "$key" -pubout) >/dev/null; then
    echo "证书与私钥不匹配" >&2
    exit 1
fi

not_after=$(openssl x509 -in "$cert" -noout -enddate | cut -d= -f2)
echo "      域名 ${DOMAIN}，证书链 ${chain_count} 张，到期时间 ${not_after}"

echo "[2/4] 上传到 ${SERVER}:${REMOTE_DIR}"
ssh "$SERVER" "mkdir -p '${REMOTE_DIR}'"
scp -q "$cert" "${SERVER}:${REMOTE_DIR}/fullchain.pem.new"
scp -q "$key" "${SERVER}:${REMOTE_DIR}/privkey.pem.new"

echo "[3/4] 主机侧复核并替换"
ssh "$SERVER" bash -s -- "$REMOTE_DIR" <<'REMOTE'
set -euo pipefail
dir="$1"
cd "$dir"

chmod 600 privkey.pem.new
# 文件能解析、私钥可用，才允许替换
openssl x509 -in fullchain.pem.new -noout -enddate
openssl pkey -in privkey.pem.new -noout -check

stamp=$(date +%Y%m%d%H%M%S)
if [ -f fullchain.pem ]; then cp -p fullchain.pem "fullchain.pem.bak.$stamp"; fi
if [ -f privkey.pem ]; then cp -p privkey.pem "privkey.pem.bak.$stamp"; fi
mv fullchain.pem.new fullchain.pem
mv privkey.pem.new privkey.pem
chmod 644 fullchain.pem
chmod 600 privkey.pem
ls -l fullchain.pem privkey.pem
REMOTE

echo "[4/4] 已替换。网关会在 60 秒内重载，确认方式："
echo "      ssh ${SERVER} \"grep -i 'cert' ${REMOTE_DIR}/../logs/GateServer.log | tail -3\""
echo "      已建立的连接不受影响，客户端重连时使用新证书。"
