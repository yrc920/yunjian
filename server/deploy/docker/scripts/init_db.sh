#!/bin/bash

# 首次启动时准备 MySQL 数据目录，建库和更新结构前先等待数据库可连接。

set -euo pipefail

MYSQL_DATA=/var/lib/mysql
SQL_FILE=/workspace/backup/yunjian.sql
: "${MYSQL_ROOT_PASSWORD:?配置 MySQL 管理员密码}"
: "${MYSQL_APP_PASSWORD:?配置 MySQL 应用密码}"

mysql_root() {
    MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysql -uroot "$@"
}

sql_string() {
    local value=$1
    value=${value//\\/\\\\}
    value=${value//\'/\'\'}
    printf "'%s'" "$value"
}

if [ ! -d "$MYSQL_DATA/mysql" ]; then
    chown -R mysql:mysql "$MYSQL_DATA"
    mysqld --initialize-insecure --user=mysql --datadir="$MYSQL_DATA"
fi

mkdir -p /var/run/mysqld
chown mysql:mysql /var/run/mysqld
mysqladmin ping >/dev/null 2>&1 || mysqld --user=mysql --datadir="$MYSQL_DATA" --daemonize

ready=0
for _ in $(seq 1 90); do
    if mysqladmin ping >/dev/null 2>&1; then ready=1; break; fi
    sleep 1
done
if [ "$ready" = 0 ]; then
    echo "[mysql] MySQL 未能启动" >&2
    exit 1
fi

if mysql -uroot -e 'SELECT 1' >/dev/null 2>&1; then
    mysql -uroot -e "ALTER USER 'root'@'localhost' IDENTIFIED BY $(sql_string "$MYSQL_ROOT_PASSWORD")"
fi

app_password=$(sql_string "$MYSQL_APP_PASSWORD")
mysql_root <<SQL
CREATE DATABASE IF NOT EXISTS yunjian DEFAULT CHARACTER SET utf8mb4;
CREATE USER IF NOT EXISTS 'yunjian_app'@'localhost' IDENTIFIED BY $app_password;
ALTER USER 'yunjian_app'@'localhost' IDENTIFIED BY $app_password;
GRANT SELECT, INSERT, UPDATE, DELETE ON yunjian.* TO 'yunjian_app'@'localhost';
CREATE USER IF NOT EXISTS 'yunjian_app'@'127.0.0.1' IDENTIFIED BY $app_password;
ALTER USER 'yunjian_app'@'127.0.0.1' IDENTIFIED BY $app_password;
GRANT SELECT, INSERT, UPDATE, DELETE ON yunjian.* TO 'yunjian_app'@'127.0.0.1';
SQL

tables=$(mysql_root -NBe "SELECT COUNT(*) FROM information_schema.tables WHERE table_schema='yunjian'")
if [ "$tables" = 0 ]; then
    if [ "${SEED_DEMO:-0}" = 1 ]; then
        mysql_root yunjian < "$SQL_FILE"
    else
        awk '/^INSERT INTO / { rows=1 } !rows { print } rows && /;[[:space:]]*$/ { rows=0 }' "$SQL_FILE" \
            | mysql_root yunjian
    fi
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
