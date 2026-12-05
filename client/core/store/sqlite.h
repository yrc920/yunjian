#pragma once

#include <QByteArray>
#include <QString>
#include <QVariant>

struct sqlite3;
struct sqlite3_stmt;

//本机库和后台搜索各持有独立连接，并在创建连接的线程中使用。
class Sqlite
{
public:
    Sqlite() = default;
    ~Sqlite();
    Sqlite(const Sqlite &) = delete;
    Sqlite &operator=(const Sqlite &) = delete;

    //空路径使用内存库。磁盘库先设置密钥，再读取表结构以确认能解密。
    bool open(const QString &path, const QByteArray &key, bool read_only = false);
    bool encrypt(const QByteArray &key); //把已有明文库转换为加密库。
    void close();
    bool isOpen() const { return _db != nullptr; }
    bool transaction(); //开始写事务。
    bool commit();
    bool rollback();
    QString error() const; //当前连接最近的错误。

private:
    friend class SqlQuery;
    bool exec(const char *sql); //事务与连接配置使用固定的 SQL。
    sqlite3 *_db = nullptr; //连接句柄，关闭前先结束查询。
    QString _open_error; //连接关闭以后仍可报告打开或解密失败的原因。
};

class SqlQuery
{
public:
    explicit SqlQuery(const Sqlite &db);
    ~SqlQuery();
    SqlQuery(const SqlQuery &) = delete;
    SqlQuery &operator=(const SqlQuery &) = delete;

    bool prepare(const QString &sql);
    void bindValue(int index, const QVariant &value); //从 0 开始绑定。
    void addBindValue(const QVariant &value); //按占位符顺序追加绑定。
    bool exec(); //执行已绑定的语句，可重绑参数后复用。
    bool exec(const QString &sql);
    bool next(); //第一行可能已由 exec 读出。
    QVariant value(int index) const;
    void finish(); //结束语句，释放结果集所占的读锁。
    QString error() const;
    QString lastQuery() const { return _sql; }

private:
    void reset(); //复用语句时保留未被覆盖的绑定值。
    sqlite3 *_db; //只借用连接，查询结束后才可关闭连接。
    sqlite3_stmt *_stmt = nullptr;
    QString _sql;
    QString _error;
    int _next_bind = 0; //下一个顺序绑定的位置。
    bool _executed = false; //语句是否已开始执行。
    bool _first_row = false; //exec 读到的首行还未交给 next。
    bool _has_row = false; //当前结果是否有可读的行。
};
