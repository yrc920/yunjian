#include "localstore.h"

#include "core/log.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QLoggingCategory>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QVariant>

//每个登录账号各有一个 SQLite 文件。关闭连接前合并 WAL，避免从不完整的主文件恢复。

namespace {
constexpr int kSchemaVersion = 8;
const char *kConnectionName = "yunjian_local";

//缓存里是完整聊天记录，同机其它账号不该读到：
//Unix 上收紧到 0700/0600，Windows 依赖用户目录 ACL 默认继承
void RestrictPermissions(const QString &path, bool directory)
{
#if defined(Q_OS_UNIX)
    QFile::Permissions permissions = QFile::ReadOwner | QFile::WriteOwner;
    if (directory)
        permissions |= QFile::ExeOwner;
    QFile::setPermissions(path, permissions);
#else
    Q_UNUSED(path);
    Q_UNUSED(directory);
#endif
}

//关闭本地缓存时跳过持久化，当前会话仍可使用内存状态。
bool CacheEnabled()
{
    //通过 Qt 的本机设置读取或写回该项偏好。
    QSettings settings(
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("config.ini")),
        QSettings::IniFormat);
    const QString text =
        settings.value(QStringLiteral("Storage/localCache"), QStringLiteral("true"))
            .toString()
            .trimmed()
            .toLower();
    return !(text == QStringLiteral("false") || text == QStringLiteral("0") ||
             text == QStringLiteral("no") || text == QStringLiteral("off"));
}

//SQLite 的明文文件有固定的 16 字节标识。
bool IsPlaintextDatabase(const QString &path)
{
    QFile file(path); //读取固定文件头来判断这是不是普通 SQLite 文件。
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = file.read(16);
    return head == QByteArrayLiteral("SQLite format 3\0");
}

} // namespace

LocalStore::LocalStore() = default;

LocalStore::~LocalStore()
{
    Close(); //析构前关闭账号缓存的数据库连接。
}

//每个账号使用独立的缓存库。库结构无法使用时，保留备份并重建，
//聊天记录由服务端同步。
bool LocalStore::Open(int uid)
{
    if (uid <= 0 || !CacheEnabled())
        return false;
    if (_ready && _uid == uid && _db.isOpen())
        return true;

    Close();
    if (!openAt(uid))
        return false;
    if (migrate()) {
        _ready = true; //更新会话就绪标志，后续入口会据此判断能否继续。
        return true;
    }

    const QString broken = _path;
    Close();
    const QString backup = broken + QStringLiteral(".bak");
    QFile::remove(backup);
    QFile::remove(broken + QStringLiteral("-wal"));
    QFile::remove(broken + QStringLiteral("-shm"));
    if (!QFile::rename(broken, backup))
        qCWarning(lcStore) << "[store] 旧库备份失败" << broken;
    else
        qCWarning(lcStore) << "[store] 本地库不可用，已备份到" << backup;

    if (!openAt(uid) || !migrate()) {
        Close();
        return false;
    }
    _ready = true; //更新会话就绪标志，后续入口会据此判断能否继续。
    return true;
}

//建目录、开连接、设 PRAGMA；建表交给 migrate，失败时可以整段重来
bool LocalStore::openAt(int uid)
{
    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (root.isEmpty()) {
        qCWarning(lcStore) << "[store] 无法定位应用数据目录，本地缓存不可用";
        return false;
    }
    const QString dir = QDir(root).filePath(QStringLiteral("users/%1").arg(uid));
    //先建好保存目录，之后才能创建目标文件。
    if (!QDir().mkpath(dir)) {
        qCWarning(lcStore) << "[store] 创建账号目录失败" << dir;
        return false;
    }
    RestrictPermissions(dir, true);
    if (!QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE"))) {
        qCWarning(lcStore) << "[store] 缺少 QSQLITE 驱动，本地缓存不可用";
        return false;
    }

    _path = QDir(dir).filePath(QStringLiteral("chat.db"));
    _uid = uid;
    _db =
        QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QString::fromLatin1(kConnectionName));
    _db.setDatabaseName(_path);
    if (!_db.open()) {
        qCWarning(lcStore) << "[store] 打开数据库失败" << _path << _db.lastError().text();
        _db = QSqlDatabase();
        //从 Qt 释放这个命名的数据库连接。
        QSqlDatabase::removeDatabase(QString::fromLatin1(kConnectionName));
        _uid = 0; //重置用户 UID。
        _path.clear(); //清空本机文件路径。
        return false;
    }
    applyPragmas();
    //WAL 与 SHM 由上面的 journal_mode 建出来，权限要和主库一起收紧
    RestrictPermissions(_path, false);
    RestrictPermissions(_path + QStringLiteral("-wal"), false);
    RestrictPermissions(_path + QStringLiteral("-shm"), false);
    if (IsPlaintextDatabase(_path))
        qCInfo(lcStore,
            "local cache=%s (plain sqlite, protected by disk encryption and owner-only permissions)",
            _path.toUtf8().constData());
    return true;
}

void LocalStore::Close()
{
    if (!_db.isValid()) {
        _ready = false; //重置会话就绪标志。
        _uid = 0; //重置用户 UID。
        _path.clear(); //清空本机文件路径。
        return;
    }
    const QString name = _db.connectionName();
    if (_db.isOpen()) {
        //WAL 里可能还有未合并的页；正常退出前合并一次，复制 .db 才是完整快照
        {
            QSqlQuery query(_db);
            //把 WAL 中待合并的内容落实到主库。
            query.exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)"));
        }
        _db.close();
    }
    _db = QSqlDatabase();
    QSqlDatabase::removeDatabase(name); //从 Qt 释放这个命名的数据库连接。
    _ready = false; //重置会话就绪标志。
    _uid = 0; //重置用户 UID。
    _path.clear(); //清空本机文件路径。
}

bool LocalStore::IsOpen() const
{
    return _ready && _db.isOpen(); //连接打开和结构准备完成两个条件都满足后，才可读取缓存。
}

//每次连接都要重设：PRAGMA 是连接级状态，不写进库文件
void LocalStore::applyPragmas()
{
    QSqlQuery query(_db);
    query.exec(QStringLiteral("PRAGMA journal_mode = WAL")); //启用 WAL，读历史时不阻塞家用写入。
    query.exec(QStringLiteral("PRAGMA synchronous = NORMAL")); //设置 SQLite 的同步落盘策略。
    query.exec(QStringLiteral("PRAGMA foreign_keys = ON")); //默认关闭，删会话要靠它级联
    //数据库被短时占用时先等待，而不是马上返回错误。
    query.exec(QStringLiteral("PRAGMA busy_timeout = 5000"));
    query.exec(QStringLiteral("PRAGMA temp_store = MEMORY")); //临时查询数据优先使用内存。
    //删除时清零空闲页：否则"清除聊天记录"只是把行从索引里摘掉，
    //正文仍留在文件里，用 strings 就能读出来
    query.exec(QStringLiteral("PRAGMA secure_delete = ON"));
}

//每步结构变更成功后再推进 user_version，失败交给 Open() 备份并重建。
bool LocalStore::migrate()
{
    QSqlQuery query(_db);
    //读取或写入 SQLite 保存的表结构版本。
    if (!query.exec(QStringLiteral("PRAGMA user_version")) || !query.next()) {
        logError(query);
        return false;
    }
    int version = query.value(0).toInt();
    query.finish(); //结束当前结果的读取。

    if (version > kSchemaVersion) {
        qCWarning(lcStore) << "[store] 库版本高于程序" << version << kSchemaVersion;
        return false;
    }
    while (version < kSchemaVersion) {
        ++version;
        bool ok = false;
        switch (version) {
        case 1:
            ok = createSchemaV1();
            break;
        case 2:
            ok = upgradeSchemaV2();
            break;
        case 3:
            ok = upgradeSchemaV3();
            break;
        case 4:
            ok = upgradeSchemaV4();
            break;
        case 5:
            ok = QSqlQuery(_db).exec(QStringLiteral(
                "ALTER TABLE thread ADD COLUMN change_cursor INTEGER NOT NULL DEFAULT 0"));
            break;
        case 6:
            ok = QSqlQuery(_db).exec(QStringLiteral(
                "ALTER TABLE message ADD COLUMN resource_ready INTEGER NOT NULL DEFAULT 1"));
            break;
        case 7:
            ok = QSqlQuery(_db).exec(QStringLiteral(
                "CREATE TABLE hidden_message (thread_id INTEGER NOT NULL, client_msg_id TEXT NOT NULL, "
                "PRIMARY KEY(thread_id, client_msg_id))"));
            break;
        case 8:
            ok = QSqlQuery(_db).exec(QStringLiteral(
                "ALTER TABLE thread ADD COLUMN hidden_after_id INTEGER NOT NULL DEFAULT -1"));
            break;
        default:
            ok = false;
            break;
        }
        if (!ok)
            return false;
        QSqlQuery bump(_db);
        if (!bump.exec(QStringLiteral("PRAGMA user_version = %1").arg(version))) {
            logError(bump);
            return false;
        }
    }
    return true;
}

bool LocalStore::createSchemaV1()
{
    //字段命名避开 SQL 保留字：签名用 signature，群用 grp
    const QStringList statements = {QStringLiteral("CREATE TABLE IF NOT EXISTS thread ("
                                                   " thread_id   INTEGER PRIMARY KEY,"
                                                   " thread_type INTEGER NOT NULL DEFAULT 1,"
                                                   " peer_uid    INTEGER NOT NULL DEFAULT 0,"
                                                   " last_time   INTEGER NOT NULL DEFAULT 0,"
                                                   " last_text   TEXT    NOT NULL DEFAULT '',"
                                                   " last_type   INTEGER NOT NULL DEFAULT 0,"
                                                   " last_sender INTEGER NOT NULL DEFAULT 0,"
                                                   " last_name   TEXT    NOT NULL DEFAULT '',"
                                                   " unread      INTEGER NOT NULL DEFAULT 0,"
                                                   " at_me       INTEGER NOT NULL DEFAULT 0,"
                                                   " draft       TEXT    NOT NULL DEFAULT '',"
                                                   " sync_cursor INTEGER NOT NULL DEFAULT 0,"
                                                   " synced_at   INTEGER NOT NULL DEFAULT 0)"),
        QStringLiteral(
            "CREATE TABLE IF NOT EXISTS message ("
            " id            INTEGER PRIMARY KEY,"
            " server_id     INTEGER UNIQUE,"
            " thread_id     INTEGER NOT NULL REFERENCES thread(thread_id) ON DELETE CASCADE,"
            " client_msg_id TEXT    NOT NULL DEFAULT '',"
            " sender_id     INTEGER NOT NULL DEFAULT 0,"
            " recv_id       INTEGER NOT NULL DEFAULT 0,"
            " msg_type      INTEGER NOT NULL DEFAULT 0,"
            " content       TEXT    NOT NULL DEFAULT '',"
            " mentions      TEXT    NOT NULL DEFAULT '',"
            " created_at    INTEGER NOT NULL DEFAULT 0,"
            " status        INTEGER NOT NULL DEFAULT 1,"
            " is_read       INTEGER NOT NULL DEFAULT 0,"
            " recalled      INTEGER NOT NULL DEFAULT 0,"
            " recalled_text TEXT    NOT NULL DEFAULT '',"
            " resource_name TEXT    NOT NULL DEFAULT '',"
            " resource_md5  TEXT    NOT NULL DEFAULT '',"
            " file_name     TEXT    NOT NULL DEFAULT '',"
            " file_size     INTEGER NOT NULL DEFAULT 0,"
            " thumb_name    TEXT    NOT NULL DEFAULT '')"),
        //群系统消息没有客户端消息号，只能约束真正由客户端产生的消息
        QStringLiteral("CREATE UNIQUE INDEX IF NOT EXISTS uk_message_client "
                       "ON message(thread_id, sender_id, client_msg_id) WHERE client_msg_id <> ''"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_message_thread_server "
                       "ON message(thread_id, server_id)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS friend ("
                       " uid       INTEGER PRIMARY KEY,"
                       " name      TEXT    NOT NULL DEFAULT '',"
                       " nick      TEXT    NOT NULL DEFAULT '',"
                       " remark    TEXT    NOT NULL DEFAULT '',"
                       " icon      TEXT    NOT NULL DEFAULT '',"
                       " sex       INTEGER NOT NULL DEFAULT 0,"
                       " signature TEXT    NOT NULL DEFAULT '',"
                       " is_friend INTEGER NOT NULL DEFAULT 1,"
                       " added_at  INTEGER NOT NULL DEFAULT 0)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS friend_tag ("
                       " uid INTEGER NOT NULL REFERENCES friend(uid) ON DELETE CASCADE,"
                       " tag TEXT    NOT NULL,"
                       " PRIMARY KEY (uid, tag))"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS grp ("
                       " thread_id    INTEGER PRIMARY KEY,"
                       " name         TEXT    NOT NULL DEFAULT '',"
                       " notice       TEXT    NOT NULL DEFAULT '',"
                       " owner_id     INTEGER NOT NULL DEFAULT 0,"
                       " my_role      INTEGER NOT NULL DEFAULT 0,"
                       " my_nick      TEXT    NOT NULL DEFAULT '',"
                       " muted        INTEGER NOT NULL DEFAULT 0,"
                       " member_count INTEGER NOT NULL DEFAULT 0,"
                       " created_at   INTEGER NOT NULL DEFAULT 0)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS group_member ("
                       " thread_id  INTEGER NOT NULL REFERENCES grp(thread_id) ON DELETE CASCADE,"
                       " uid        INTEGER NOT NULL,"
                       " role       INTEGER NOT NULL DEFAULT 0,"
                       " group_nick TEXT    NOT NULL DEFAULT '',"
                       " joined_at  INTEGER NOT NULL DEFAULT 0,"
                       " name       TEXT    NOT NULL DEFAULT '',"
                       " nick       TEXT    NOT NULL DEFAULT '',"
                       " icon       TEXT    NOT NULL DEFAULT '',"
                       " sex        INTEGER NOT NULL DEFAULT 0,"
                       " PRIMARY KEY (thread_id, uid))")};

    for (const QString &sql : statements) {
        QSqlQuery query(_db);
        if (!query.exec(sql)) {
            logError(sql);
            return false;
        }
    }
    return true;
}

//会话预览需要单独记录撤回状态，空正文也可能是有效消息。
bool LocalStore::upgradeSchemaV2()
{
    QSqlQuery query(_db);
    const QString sql =
        QStringLiteral("ALTER TABLE thread ADD COLUMN last_recalled INTEGER NOT NULL DEFAULT 0");
    if (!query.exec(sql)) {
        logError(sql);
        return false;
    }
    return true;
}

//群的离开状态与消息历史分开保存，离群后仍可查看本机消息。
bool LocalStore::upgradeSchemaV3()
{
    QSqlQuery query(_db);
    const QString sql =
        QStringLiteral("ALTER TABLE grp ADD COLUMN left_state INTEGER NOT NULL DEFAULT 0");
    if (!query.exec(sql)) {
        logError(sql);
        return false;
    }
    return true;
}

//置顶和隐藏只在本机生效，群免打扰从群资料读取。
bool LocalStore::upgradeSchemaV4()
{
    const QStringList statements = {
        QStringLiteral("ALTER TABLE thread ADD COLUMN pinned INTEGER NOT NULL DEFAULT 0"),
        QStringLiteral("ALTER TABLE thread ADD COLUMN muted INTEGER NOT NULL DEFAULT 0"),
        QStringLiteral("ALTER TABLE thread ADD COLUMN hidden INTEGER NOT NULL DEFAULT 0")};
    for (const QString &sql : statements) {
        QSqlQuery query(_db);
        if (!query.exec(sql)) {
            logError(sql);
            return false;
        }
    }
    return true;
}

void LocalStore::logError(const QString &sql) const
{
    //把失败的 SQL 与驱动错误一起记录，便于区分语句和库状态的问题。
    qCWarning(lcStore) << "[store]" << (_db.isValid() ? _db.lastError().text() : QString()) << sql;
}

void LocalStore::logError(const QSqlQuery &query) const
{
    //把失败的 SQL 与驱动错误一起记录，便于区分语句和库状态的问题。
    qCWarning(lcStore) << "[store]" << query.lastError().text() << query.lastQuery();
}

//QString 默认构造是 null，Qt 会把它绑成 SQL NULL，碰到 NOT NULL 列直接整行失败。
//文本列统一走这里：null 与空串在业务上是同一个意思，落库时都写成空串
QVariant LocalStore::textValue(const QString &value)
{
    //空 QString 需要绑定为空串，避免向非空列传入 SQL NULL。
    return QVariant(value.isNull() ? QStringLiteral("") : value);
}
