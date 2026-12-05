#include "sqlite.h"

#include "sqlite3mc_amalgamation.h"

#include <QMetaType>

Sqlite::~Sqlite()
{
    close();
}

bool Sqlite::open(const QString &path, const QByteArray &key, bool read_only)
{
    close();
    _open_error.clear();
    const QByteArray file = path.isEmpty() ? QByteArray(":memory:") : path.toUtf8();
    const int flags = read_only ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    if (sqlite3_open_v2(file.constData(), &_db, flags, nullptr) == SQLITE_OK &&
        (key.isEmpty() || sqlite3_key(_db, key.constData(), key.size()) == SQLITE_OK)) {
        sqlite3_busy_timeout(_db, 5000);
        sqlite3_db_config(_db, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr);
        if (exec("SELECT name FROM sqlite_schema LIMIT 1"))
            return true;
    }
    _open_error = error();
    close();
    return false;
}

bool Sqlite::encrypt(const QByteArray &key)
{
    //转换明文库前先合并 WAL，再切回回滚日志，让重加密改到主库里的所有页。
    return _db && !key.isEmpty() && exec("PRAGMA wal_checkpoint(TRUNCATE)") &&
           exec("PRAGMA journal_mode=DELETE") &&
           sqlite3_rekey(_db, key.constData(), key.size()) == SQLITE_OK;
}

void Sqlite::close()
{
    if (_db)
        sqlite3_close_v2(_db);
    _db = nullptr;
}

bool Sqlite::exec(const char *sql)
{
    return _db && sqlite3_exec(_db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool Sqlite::transaction() { return exec("BEGIN IMMEDIATE"); }
bool Sqlite::commit() { return exec("COMMIT"); }
bool Sqlite::rollback() { return exec("ROLLBACK"); }

QString Sqlite::error() const
{
    return _db ? QString::fromUtf8(sqlite3_errmsg(_db)) : _open_error;
}

SqlQuery::SqlQuery(const Sqlite &db) : _db(db._db) {}

SqlQuery::~SqlQuery()
{
    finish();
}

bool SqlQuery::prepare(const QString &sql)
{
    finish();
    _sql = sql;
    _error.clear();
    if (!_db)
        return false;
    const QByteArray utf8 = sql.toUtf8();
    if (sqlite3_prepare_v2(_db, utf8.constData(), utf8.size(), &_stmt, nullptr) == SQLITE_OK)
        return _stmt != nullptr;
    _error = QString::fromUtf8(sqlite3_errmsg(_db));
    return false;
}

void SqlQuery::reset()
{
    if (_executed) {
        sqlite3_reset(_stmt);
        _error.clear();
        _next_bind = 0;
        _executed = false;
    }
}

void SqlQuery::bindValue(int index, const QVariant &value)
{
    if (!_stmt)
        return;
    reset();
    const int parameter = index + 1; //SQLite 的绑定编号从 1 开始。
    int result;
    if (value.isNull()) {
        result = sqlite3_bind_null(_stmt, parameter);
    } else if (value.typeId() == QMetaType::QString) {
        const QByteArray text = value.toString().toUtf8();
        result = sqlite3_bind_text(_stmt, parameter, text.constData(), text.size(), SQLITE_TRANSIENT);
    } else {
        result = sqlite3_bind_int64(_stmt, parameter, value.toLongLong());
    }
    if (result != SQLITE_OK)
        _error = QString::fromUtf8(sqlite3_errstr(result));
}

void SqlQuery::addBindValue(const QVariant &value)
{
    reset();
    bindValue(_next_bind++, value);
}

bool SqlQuery::exec()
{
    if (!_stmt)
        return false;
    reset();
    if (!_error.isEmpty())
        return false;
    const int result = sqlite3_step(_stmt);
    _executed = true;
    _first_row = result == SQLITE_ROW;
    _has_row = false;
    if (result == SQLITE_ROW || result == SQLITE_DONE)
        return true;
    _error = QString::fromUtf8(sqlite3_errmsg(_db));
    return false;
}

bool SqlQuery::exec(const QString &sql)
{
    return prepare(sql) && exec();
}

bool SqlQuery::next()
{
    if (_first_row) {
        _first_row = false;
        _has_row = true;
    } else if (_has_row) {
        const int result = sqlite3_step(_stmt);
        _has_row = result == SQLITE_ROW;
        if (!_has_row && result != SQLITE_DONE)
            _error = QString::fromUtf8(sqlite3_errmsg(_db));
    }
    return _has_row;
}

QVariant SqlQuery::value(int index) const
{
    if (!_has_row || index < 0 || index >= sqlite3_column_count(_stmt))
        return {};
    if (sqlite3_column_type(_stmt, index) == SQLITE_INTEGER)
        return QVariant::fromValue(static_cast<qint64>(sqlite3_column_int64(_stmt, index)));
    if (sqlite3_column_type(_stmt, index) != SQLITE_TEXT)
        return {};
    const auto text = reinterpret_cast<const char *>(sqlite3_column_text(_stmt, index));
    return QString::fromUtf8(text, sqlite3_column_bytes(_stmt, index));
}

void SqlQuery::finish()
{
    sqlite3_finalize(_stmt);
    _stmt = nullptr;
    _next_bind = 0;
    _executed = false;
    _first_row = false;
    _has_row = false;
}

QString SqlQuery::error() const
{
    return _error;
}
