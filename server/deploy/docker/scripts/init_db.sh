#!/bin/bash

# 首次启动建库、建应用账号并导入表结构；已有库只补齐后续迁移，不重复导入。
# MySQL 由独立容器提供：这里只通过 TCP 连接，不初始化数据目录，也不管理服务进程。

set -euo pipefail

HOST="${MYSQL_HOST:-mysql}"
PORT="${MYSQL_PORT:-3306}"
SQL_FILE=/workspace/backup/yunjian.sql
: "${MYSQL_ROOT_PASSWORD:?配置 MySQL 管理员密码}"
: "${MYSQL_APP_PASSWORD:?配置 MySQL 应用密码}"

mysql_root() {
    MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysql -h "$HOST" -P "$PORT" -uroot \
        --default-character-set=utf8mb4 "$@"
}

mysql_admin() {
    MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysqladmin -h "$HOST" -P "$PORT" -uroot "$@"
}

sql_string() {
    local value=$1
    value=${value//\\/\\\\}
    value=${value//\'/\'\'}
    printf "'%s'" "$value"
}

ready=0
for _ in $(seq 1 90); do
    if mysql_admin ping --silent >/dev/null 2>&1; then
        ready=1
        break
    fi
    sleep 2
done
if [ "$ready" = 0 ]; then
    echo "[mysql] 无法连接 ${HOST}:${PORT}" >&2
    exit 1
fi

# 业务账号从其他容器连入，来源地址不固定，统一建在 '%' 上；
# 端口只映射到宿主机回环，公网访问不到。
app_password=$(sql_string "$MYSQL_APP_PASSWORD")
mysql_root <<SQL
CREATE DATABASE IF NOT EXISTS yunjian DEFAULT CHARACTER SET utf8mb4;
CREATE USER IF NOT EXISTS 'yunjian_app'@'%' IDENTIFIED BY $app_password;
ALTER USER 'yunjian_app'@'%' IDENTIFIED BY $app_password;
GRANT SELECT, INSERT, UPDATE, DELETE ON yunjian.* TO 'yunjian_app'@'%';
SQL

tables=$(mysql_root -NBe "SELECT COUNT(*) FROM information_schema.tables WHERE table_schema='yunjian'")
if [ "$tables" = 0 ]; then
    echo "[mysql] 空库，导入表结构"
    # 快照里带联调数据，线上只取建表语句
    awk '/^INSERT INTO / { rows=1 } !rows { print } rows && /;[[:space:]]*$/ { rows=0 }' "$SQL_FILE" \
        | mysql_root yunjian
fi

column_exists() {
    [ "$(mysql_root -NBe "SELECT COUNT(*) FROM information_schema.columns
        WHERE table_schema='yunjian' AND table_name='$1' AND column_name='$2'")" = 1 ]
}
if ! column_exists user deleted_at; then
    mysql_root yunjian -e 'ALTER TABLE user ADD COLUMN deleted_at DATETIME DEFAULT NULL'
fi
if ! column_exists conversation change_revision; then
    mysql_root yunjian -e 'ALTER TABLE conversation ADD COLUMN change_revision BIGINT UNSIGNED NOT NULL DEFAULT 0'
fi
if ! column_exists chat_message change_seq; then
    mysql_root yunjian -e 'ALTER TABLE chat_message ADD COLUMN change_seq BIGINT UNSIGNED NOT NULL DEFAULT 0'
fi
for spec in 'conversation idx_conversation_owner owner_id,state' 'chat_message idx_chat_changes thread_id,change_seq' \
    'conversation idx_conversation_icon icon_owner,icon' 'chat_message idx_chat_sender_resource sender_id,msg_type' \
    'chat_message_archive idx_archive_sender_resource sender_id,msg_type'; do
    read -r table index columns <<< "$spec"
    found=$(mysql_root -NBe "SELECT COUNT(*) FROM information_schema.statistics
        WHERE table_schema='yunjian' AND table_name='$table' AND index_name='$index'")
    if [ "$found" = 0 ]; then
        mysql_root yunjian -e "CREATE INDEX $index ON $table ($columns)"
    fi
done
echo "[mysql] 库与迁移已就绪"
