#include "localstore.h"

#include "core/log.h"
#include "core/state/chatdata.h"

#include <algorithm>
#include <QDateTime>
#include <QLoggingCategory>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QUuid>
#include <QVariant>
#include <QVector>

//消息入库、分页和搜索都以当前账号为界。实时消息和同步游标分别写，避免晚到的分页漏消息。

namespace {
//所有消息查询共用一份列清单，保证字段顺序与 readMessage 一一对应
const char *kMessageColumns =
    "server_id, client_msg_id, thread_id, sender_id, recv_id, msg_type, content, "
    "mentions, created_at, status, is_read, recalled, recalled_text, "
    "resource_name, resource_md5, file_name, file_size, thumb_name, resource_ready";
constexpr int kMessageColumnCount = 19;

StoredMessage readMessage(const QSqlQuery &query)
{
    StoredMessage message;
    message.server_id = query.value(0).toLongLong();
    message.client_msg_id = query.value(1).toString();
    message.thread_id = query.value(2).toLongLong();
    message.sender_id = query.value(3).toInt();
    message.recv_id = query.value(4).toInt();
    message.msg_type = query.value(5).toInt();
    message.content = query.value(6).toString();
    message.mentions = query.value(7).toString();
    message.created_at = query.value(8).toLongLong(); //读取落库的时间戳，界面显示时再做格式化。
    message.status = query.value(9).toInt();
    message.is_read = query.value(10).toBool();
    message.recalled = query.value(11).toBool();
    message.recalled_text = query.value(12).toString();
    message.resource_name = query.value(13).toString();
    message.resource_md5 = query.value(14).toString();
    message.file_name = query.value(15).toString();
    message.file_size = query.value(16).toLongLong();
    message.thumb_name = query.value(17).toString();
    message.resource_ready = query.value(18).toBool(); //保留附件的服务端就绪状态。
    return message;
}
}

void LocalStore::EnsureThread(qint64 thread_id, int thread_type, int peer_uid)
{
    if (!IsOpen() || thread_id <= 0)
        return;
    QSqlQuery query(_db);
    //只补行，不覆盖已有类型：预览、未读这些调用点并不知道会话是单聊还是群聊，
    //让它们带上默认值去写会把群会话改成单聊
    query.prepare(
        QStringLiteral("INSERT INTO thread(thread_id, thread_type, peer_uid) VALUES(?, ?, ?) "
                       "ON CONFLICT(thread_id) DO NOTHING"));
    query.addBindValue(thread_id);
    query.addBindValue(thread_type);
    query.addBindValue(peer_uid);
    if (!query.exec())
        logError(query);
}

//只推进最后活动时间：服务端下发的时间可能比本地预览旧（本地已经收到更新的消息）
void LocalStore::SaveThreadTime(qint64 thread_id, qint64 last_time)
{
    if (!IsOpen() || thread_id <= 0 || last_time <= 0)
        return;
    QSqlQuery query(_db);
    //写回本机会话表，只修改条件命中的记录。
    query.prepare(QStringLiteral(
        "UPDATE thread SET last_time = CASE WHEN ? > last_time THEN ? ELSE last_time END "
        "WHERE thread_id = ?"));
    query.addBindValue(last_time);
    query.addBindValue(last_time);
    query.addBindValue(thread_id);
    if (!query.exec())
        logError(query);
}

//列表预览：只保留最后一条的形状，足够渲染"谁说了什么"，不必存整条消息
void LocalStore::SaveThreadPreview(qint64 thread_id, qint64 last_time, const QString &text,
    int type, int sender, const QString &file_name, bool recalled)
{
    if (!IsOpen() || thread_id <= 0)
        return;
    QSqlQuery query(_db);
    //写回本机会话表，只修改条件命中的记录。
    query.prepare(
        QStringLiteral("UPDATE thread SET last_time = ?, last_text = ?, last_type = ?, "
                       "last_sender = ?, last_name = ?, last_recalled = ? WHERE thread_id = ?"));
    query.addBindValue(last_time);
    query.addBindValue(textValue(text));
    query.addBindValue(type);
    query.addBindValue(sender);
    query.addBindValue(textValue(file_name));
    query.addBindValue(recalled ? 1 : 0);
    query.addBindValue(thread_id);
    if (!query.exec())
        logError(query);
}

//撤回与删除之后重算预览：库里的最后一条才是会话行该显示的内容。
//不做这一步，重启后列表会继续显示已经撤回或已被删除的正文
void LocalStore::RefreshThreadPreview(qint64 thread_id)
{
    if (!IsOpen() || thread_id <= 0)
        return;
    QSqlQuery query(_db);
    query.prepare(
        QStringLiteral("SELECT msg_type, content, sender_id, created_at, file_name, recalled "
                       "FROM message WHERE thread_id = ? "
                       "ORDER BY (server_id IS NULL) DESC, server_id DESC, id DESC LIMIT 1"));
    query.addBindValue(thread_id);
    if (!query.exec()) {
        logError(query);
        return;
    }
    if (!query.next()) {
        QSqlQuery clear(_db);
        clear.prepare(QStringLiteral(
            "UPDATE thread SET last_time = 0, last_text = '', last_type = 0, "
            "last_sender = 0, last_name = '', last_recalled = 0 WHERE thread_id = ?"));
        clear.addBindValue(thread_id);
        if (!clear.exec())
            logError(clear);
        return;
    }
    const int type = query.value(0).toInt();
    const QString content = query.value(1).toString();
    const int sender = query.value(2).toInt();
    const qint64 time = query.value(3).toLongLong();
    const QString file_name = query.value(4).toString();
    const bool recalled = query.value(5).toBool();
    query.finish(); //结束当前结果的读取。
    SaveThreadPreview(thread_id, time, content, type, sender, file_name, recalled);
}

//未读只在库里做算术：读-改-写交给 SQLite，避免并发覆盖
void LocalStore::SaveThreadUnread(qint64 thread_id, int unread, bool at_me)
{
    if (!IsOpen() || thread_id <= 0)
        return;
    QSqlQuery query(_db);
    //写回本机会话表，只修改条件命中的记录。
    query.prepare(QStringLiteral("UPDATE thread SET unread = ?, at_me = ? WHERE thread_id = ?"));
    query.addBindValue(qMax(0, unread));
    query.addBindValue(at_me ? 1 : 0);
    query.addBindValue(thread_id);
    if (!query.exec())
        logError(query);
}

void LocalStore::SaveThreadDraft(qint64 thread_id, const QString &html)
{
    if (!IsOpen() || thread_id <= 0)
        return;
    QSqlQuery query(_db);
    //写回本机会话表，只修改条件命中的记录。
    query.prepare(QStringLiteral("UPDATE thread SET draft = ? WHERE thread_id = ?"));
    query.addBindValue(textValue(html));
    query.addBindValue(thread_id);
    if (!query.exec())
        logError(query);
}

//一起写回本机整理状态，保留独立的消息与草稿数据。
void LocalStore::SaveThreadFlags(qint64 thread_id, bool pinned, bool muted,
    ThreadVisibility visibility, qint64 hidden_after_id)
{
    if (!IsOpen() || thread_id <= 0)
        return;
    QSqlQuery query(_db);
    query.prepare(QStringLiteral("UPDATE thread SET pinned = ?, muted = ?, hidden = ?, "
                                 "hidden_after_id = ? WHERE thread_id = ?"));
    query.addBindValue(pinned ? 1 : 0);
    query.addBindValue(muted ? 1 : 0);
    query.addBindValue(static_cast<int>(visibility));
    query.addBindValue(hidden_after_id);
    query.addBindValue(thread_id);
    if (!query.exec())
        logError(query);
}

QString LocalStore::LoadDraft(qint64 thread_id) const
{
    if (!IsOpen() || thread_id <= 0)
        return {};
    QSqlQuery query(_db);
    query.prepare(QStringLiteral("SELECT draft FROM thread WHERE thread_id = ?"));
    query.addBindValue(thread_id);
    if (!query.exec() || !query.next())
        return {};
    return query.value(0).toString();
}

QVector<StoredThread> LocalStore::LoadThreads() const
{
    QVector<StoredThread> threads;
    if (!IsOpen())
        return threads;
    QSqlQuery query(_db);
    if (!query.exec(QStringLiteral(
            "SELECT thread_id, thread_type, peer_uid, last_time, last_text, last_type, "
            "last_sender, last_name, unread, at_me, draft, sync_cursor, last_recalled, "
            "pinned, muted, hidden, hidden_after_id FROM thread"))) {
        logError(query);
        return threads;
    }
    while (query.next()) {
        StoredThread thread;
        thread.thread_id = query.value(0).toLongLong();
        thread.thread_type = query.value(1).toInt();
        thread.peer_uid = query.value(2).toInt();
        thread.last_time = query.value(3).toLongLong(); //写回最近活动时间，用于列表排序。
        thread.last_text = query.value(4).toString();
        thread.last_type = query.value(5).toInt();
        thread.last_sender = query.value(6).toInt();
        thread.last_name = query.value(7).toString();
        thread.unread = query.value(8).toInt();
        thread.at_me = query.value(9).toBool();
        thread.draft = query.value(10).toString();
        thread.sync_cursor = query.value(11).toLongLong();
        thread.last_recalled = query.value(12).toBool(); //把撤回状态和预览正文分开存。
        thread.pinned = query.value(13).toBool();
        thread.muted = query.value(14).toBool();
        thread.visibility = static_cast<ThreadVisibility>(query.value(15).toInt());
        thread.hidden_after_id = query.value(16).toLongLong();
        threads.push_back(thread);
    }
    return threads;
}

qint64 LocalStore::LastKnownMessageId(qint64 thread_id) const
{
    if (!IsOpen() || thread_id <= 0)
        return 0;

    QSqlQuery query(_db);
    //实时消息先于补页到达时，已落盘的消息号可能大于同步游标。
    query.prepare(QStringLiteral(
        "SELECT MAX(sync_cursor, COALESCE((SELECT MAX(server_id) FROM message "
        "WHERE thread_id = ?), 0)) FROM thread WHERE thread_id = ?"));
    query.addBindValue(thread_id);
    query.addBindValue(thread_id);
    if (!query.exec()) {
        logError(query);
        return 0;
    }
    return query.next() ? query.value(0).toLongLong() : 0;
}

bool LocalStore::ContainsMessage(qint64 message_id) const
{
    if (!IsOpen() || message_id <= 0)
        return false;
    QSqlQuery query(_db);
    query.prepare(QStringLiteral("SELECT 1 FROM message WHERE server_id = ?"));
    query.addBindValue(message_id);
    return query.exec() && query.next();
}

qint64 LocalStore::SyncCursor(qint64 thread_id, bool changes) const
{
    if (!IsOpen() || thread_id <= 0)
        return 0;
    QSqlQuery query(_db);
    query.prepare(changes ? QStringLiteral("SELECT change_cursor FROM thread WHERE thread_id = ?")
                          : QStringLiteral("SELECT sync_cursor FROM thread WHERE thread_id = ?"));
    query.addBindValue(thread_id);
    if (!query.exec() || !query.next())
        return 0;
    return query.value(0).toLongLong();
}

bool LocalStore::IsMessageHidden(qint64 thread_id, const QString &client_id) const
{
    if (!IsOpen() || thread_id <= 0 || client_id.isEmpty())
        return false;
    QSqlQuery query(_db);
    //从本机的消息隐藏记录读取这次处理需要的数据。
    query.prepare(
        QStringLiteral("SELECT 1 FROM hidden_message WHERE thread_id=? AND client_msg_id=?"));
    query.addBindValue(thread_id);
    query.addBindValue(client_id);
    return query.exec() && query.next();
}

bool LocalStore::SaveMessages(qint64 thread_id, int thread_type, int peer_uid,
    const QVector<StoredMessage> &batch, qint64 cursor, bool changes)
{
    if (!IsOpen() || thread_id <= 0 || (batch.isEmpty() && cursor <= 0))
        return false;
    EnsureThread(thread_id, thread_type, peer_uid);
    if (!_db.transaction()) {
        logError(QStringLiteral("BEGIN"));
        return false;
    }

    QSqlQuery query(_db);
    //把本次收到的数据写入本机消息表。
    query.prepare(QStringLiteral(
        "INSERT INTO message(server_id, thread_id, client_msg_id, sender_id, recv_id, "
        "msg_type, content, mentions, created_at, status, is_read, recalled, recalled_text, "
        "resource_name, resource_md5, file_name, file_size, thumb_name, resource_ready) "
        "SELECT ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ? "
        "WHERE NOT EXISTS(SELECT 1 FROM hidden_message WHERE thread_id=? AND client_msg_id=?) "
        "ON CONFLICT DO UPDATE SET "
        "server_id = COALESCE(excluded.server_id, message.server_id),"
        "client_msg_id = excluded.client_msg_id,"
        "sender_id = excluded.sender_id,"
        "recv_id = excluded.recv_id,"
        "msg_type = CASE WHEN message.recalled OR excluded.recalled THEN 0 ELSE excluded.msg_type END,"
        "content = CASE WHEN message.recalled OR excluded.recalled THEN '' ELSE excluded.content END,"
        "mentions = CASE WHEN message.recalled OR excluded.recalled THEN '' ELSE excluded.mentions END,"
        "created_at = excluded.created_at,"
        "status = CASE WHEN message.is_read THEN message.status ELSE excluded.status END,"
        "is_read = MAX(message.is_read, excluded.is_read),"
        "recalled = MAX(message.recalled, excluded.recalled),"
        "recalled_text = COALESCE(NULLIF(excluded.recalled_text, ''), message.recalled_text),"
        "resource_name = CASE WHEN message.recalled OR excluded.recalled THEN '' ELSE excluded.resource_name END,"
        "resource_md5 = CASE WHEN message.recalled OR excluded.recalled THEN '' ELSE excluded.resource_md5 END,"
        "file_name = CASE WHEN message.recalled OR excluded.recalled THEN '' ELSE excluded.file_name END,"
        "file_size = CASE WHEN message.recalled OR excluded.recalled THEN 0 ELSE excluded.file_size END,"
        "thumb_name = CASE WHEN message.recalled OR excluded.recalled THEN '' ELSE excluded.thumb_name END,"
        "resource_ready = MAX(message.resource_ready, excluded.resource_ready)"));

    bool ok = true;
    for (const StoredMessage &message : batch) {
        //位置绑定必须按序号覆盖：addBindValue 会累加，第二次 exec 就会参数个数不符
        query.bindValue(0, message.server_id > 0 ? QVariant(message.server_id) : QVariant());
        query.bindValue(1, thread_id);
        query.bindValue(2, textValue(message.client_msg_id));
        query.bindValue(3, message.sender_id);
        query.bindValue(4, message.recv_id);
        query.bindValue(5, message.msg_type);
        query.bindValue(6, textValue(message.content));
        query.bindValue(7, textValue(message.mentions));
        query.bindValue(8, message.created_at);
        query.bindValue(9, message.status);
        query.bindValue(10, message.is_read ? 1 : 0);
        query.bindValue(11, message.recalled ? 1 : 0);
        query.bindValue(12, textValue(message.recalled_text));
        query.bindValue(13, textValue(message.resource_name));
        query.bindValue(14, textValue(message.resource_md5));
        query.bindValue(15, textValue(message.file_name));
        query.bindValue(16, message.file_size);
        query.bindValue(17, textValue(message.thumb_name));
        query.bindValue(18, message.resource_ready ? 1 : 0);
        query.bindValue(19, thread_id);
        query.bindValue(20, textValue(message.client_msg_id));
        if (!query.exec()) {
            logError(query);
            ok = false;
            break;
        }
    }

    if (ok && cursor > 0) {
        const qint64 now = QDateTime::currentSecsSinceEpoch(); //记录本次处理的时刻，用于下面的比较或入库。
        QSqlQuery bump(_db);
        const QString field =
            changes ? QStringLiteral("change_cursor") : QStringLiteral("sync_cursor");
        bump.prepare(
            QStringLiteral("UPDATE thread SET %1=MAX(?, %1), synced_at=? WHERE thread_id=?")
                .arg(field));
        bump.addBindValue(cursor);
        bump.addBindValue(now);
        bump.addBindValue(thread_id);
        if (!bump.exec()) {
            logError(bump);
            ok = false;
        }
    }

    if (ok && _db.commit())
        return true;
    if (ok)
        logError(QStringLiteral("COMMIT messages"));
    _db.rollback();
    return false;
}

void LocalStore::SaveMessage(
    qint64 thread_id, int thread_type, int peer_uid, const StoredMessage &message)
{
    //单条实时消息用同一套事务写入，但不给它推进历史分页游标。
    SaveMessages(thread_id, thread_type, peer_uid, QVector<StoredMessage>{message}, 0);
}

//回执补号：先尝试就地更新占位行；若唯一索引冲突（同步已先落库），
//留下同步那条、删掉本地占位，避免出现两条同样的消息
//同步页可能已经插入正式记录，收到确认时要先检查是否还有待合并的占位项。
void LocalStore::UpdateMessageAck(
    qint64 thread_id, const QString &client_msg_id, qint64 server_id, qint64 created_at, int status)
{
    if (!IsOpen() || thread_id <= 0 || client_msg_id.isEmpty())
        return;
    if (!_db.transaction()) {
        logError(QStringLiteral("BEGIN"));
        return;
    }
    QSqlQuery update(_db);
    update.prepare(QStringLiteral(
        "UPDATE OR IGNORE message SET server_id = ?, created_at = ?, status = ?, "
        "is_read = MAX(is_read, ?) WHERE thread_id = ? AND client_msg_id = ? AND server_id IS NULL"));
    update.addBindValue(server_id);
    update.addBindValue(created_at);
    update.addBindValue(status);
    update.addBindValue(status == static_cast<int>(ChatMessageStatus::Read) ? 1 : 0);
    update.addBindValue(thread_id);
    update.addBindValue(textValue(client_msg_id));
    bool ok = update.exec();
    if (!ok)
        logError(update);

    QSqlQuery cleanup(_db);
    cleanup.prepare(QStringLiteral(
        "DELETE FROM message WHERE thread_id = ? AND client_msg_id = ? AND server_id IS NULL"));
    cleanup.addBindValue(thread_id);
    cleanup.addBindValue(textValue(client_msg_id));
    if (ok && !cleanup.exec()) {
        logError(cleanup);
        ok = false;
    }

    if (ok)
        _db.commit();
    else
        _db.rollback();
}

//撤回后正文与资源名一起清空：本地副本不该继续保留别人已经撤回的内容
void LocalStore::MarkRecalled(qint64 server_id, const QString &recalled_text)
{
    if (!IsOpen() || server_id <= 0)
        return;
    //先取所属会话：撤回的通知只带消息号，刷新预览需要 thread_id
    qint64 thread_id = 0;
    {
        QSqlQuery find(_db);
        find.prepare(QStringLiteral("SELECT thread_id FROM message WHERE server_id = ?"));
        find.addBindValue(server_id);
        if (find.exec() && find.next())
            thread_id = find.value(0).toLongLong();
    }

    QSqlQuery query(_db);
    //写回本机消息表，只修改条件命中的记录。
    query.prepare(QStringLiteral(
        "UPDATE message SET recalled = 1, msg_type = 0, content = '', mentions = '', resource_name = '', "
        "resource_md5 = '', file_name = '', file_size = 0, thumb_name = '', "
        "recalled_text = COALESCE(NULLIF(?, ''), recalled_text) WHERE server_id = ?"));
    query.addBindValue(textValue(recalled_text));
    query.addBindValue(server_id);
    if (!query.exec()) {
        logError(query);
        return;
    }
    if (thread_id > 0)
        RefreshThreadPreview(thread_id);
}

void LocalStore::MarkReadTo(qint64 thread_id, int self_uid, qint64 up_to_message_id)
{
    if (!IsOpen() || thread_id <= 0 || self_uid <= 0 || up_to_message_id <= 0)
        return;
    QSqlQuery query(_db);
    //写回本机消息表，只修改条件命中的记录。
    query.prepare(
        QStringLiteral("UPDATE message SET status = 4, is_read = 1 "
                       "WHERE thread_id = ? AND sender_id = ? AND server_id <= ? AND is_read = 0"));
    query.addBindValue(thread_id);
    query.addBindValue(self_uid);
    query.addBindValue(up_to_message_id);
    if (!query.exec())
        logError(query);
}

void LocalStore::DeleteMessage(qint64 thread_id, const QString &client_msg_id)
{
    if (!IsOpen() || thread_id <= 0 || client_msg_id.isEmpty())
        return;
    QSqlQuery query(_db);
    //按条件从本机消息表删除相关记录。
    query.prepare(QStringLiteral("DELETE FROM message WHERE thread_id = ? AND client_msg_id = ?"));
    query.addBindValue(thread_id);
    query.addBindValue(textValue(client_msg_id));
    if (!query.exec()) {
        logError(query);
        return;
    }
    RefreshThreadPreview(thread_id); //删的正好是最后一条时，会话行的预览必须跟着回退到上一条
}

//批量删除本机消息：服务端消息号与未回执消息的客户端 ID 分别处理，事务内一次完成
void LocalStore::DeleteMessages(
    qint64 thread_id, const QVector<qint64> &server_ids, const QStringList &client_ids)
{
    if (!IsOpen() || thread_id <= 0 || (server_ids.isEmpty() && client_ids.isEmpty()))
        return;

    if (!_db.transaction()) {
        qCWarning(lcStore) << "[localstore] delete transaction failed" << _db.lastError().text();
        return;
    }

    bool ok = true;
    QSqlQuery hideServer(_db);
    hideServer.prepare(
        QStringLiteral("INSERT OR IGNORE INTO hidden_message SELECT thread_id, client_msg_id "
                       "FROM message WHERE thread_id=? AND server_id=? AND client_msg_id<>''"));
    QSqlQuery hideClient(_db);
    hideClient.prepare(QStringLiteral("INSERT OR IGNORE INTO hidden_message VALUES(?, ?)"));
    for (const qint64 server_id : server_ids) {
        if (server_id <= 0)
            continue;
        hideServer.bindValue(0, thread_id);
        hideServer.bindValue(1, server_id);
        if (!hideServer.exec()) {
            logError(hideServer);
            ok = false;
            break;
        }
        QSqlQuery query(_db);
        //按条件从本机消息表删除相关记录。
        query.prepare(QStringLiteral("DELETE FROM message WHERE thread_id = ? AND server_id = ?"));
        query.addBindValue(thread_id);
        query.addBindValue(server_id);
        if (!query.exec()) {
            logError(query);
            ok = false;
            break;
        }
    }
    if (ok) {
        for (const QString &client_id : client_ids) {
            if (client_id.isEmpty())
                continue;
            hideClient.bindValue(0, thread_id);
            hideClient.bindValue(1, client_id);
            if (!hideClient.exec()) {
                logError(hideClient);
                ok = false;
                break;
            }
            QSqlQuery query(_db);
            //按条件从本机消息表删除相关记录。
            query.prepare(
                QStringLiteral("DELETE FROM message WHERE thread_id = ? AND client_msg_id = ?"));
            query.addBindValue(thread_id);
            query.addBindValue(textValue(client_id));
            if (!query.exec()) {
                logError(query);
                ok = false;
                break;
            }
        }
    }

    if (!ok) {
        _db.rollback();
        return;
    }
    if (!_db.commit()) {
        qCWarning(lcStore) << "[localstore] delete commit failed" << _db.lastError().text();
        return;
    }
    RefreshThreadPreview(thread_id);
}

//清空一个会话的消息，但保留 sync_cursor 与 last_time：
//游标留着，下一次登录不会把刚清掉的历史又全量拉回来；时间留着，会话行不会突然沉到列表底部
void LocalStore::ClearThreadMessages(qint64 thread_id)
{
    if (!IsOpen() || thread_id <= 0)
        return;
    if (!_db.transaction()) {
        logError(QStringLiteral("BEGIN"));
        return;
    }
    QSqlQuery preview(_db);
    preview.prepare(QStringLiteral(
        "UPDATE thread SET last_text = '', last_type = 0, last_sender = 0, "
        "last_name = '', last_recalled = 0, draft = '', sync_cursor = MAX(sync_cursor, "
        "COALESCE((SELECT MAX(server_id) FROM message WHERE thread_id = ?), 0)) "
        "WHERE thread_id = ?"));
    preview.addBindValue(thread_id);
    preview.addBindValue(thread_id);
    bool ok = preview.exec();
    if (!ok)
        logError(preview);

    QSqlQuery remove(_db);
    remove.prepare(QStringLiteral("DELETE FROM message WHERE thread_id = ?"));
    remove.addBindValue(thread_id);
    if (ok && !remove.exec()) {
        logError(remove);
        ok = false;
    }

    if (ok)
        _db.commit();
    else
        _db.rollback();
}

//清空全部消息：会话、好友、群与游标都保留，只是历史没了
void LocalStore::ClearAllMessages()
{
    if (!IsOpen())
        return;
    if (!_db.transaction()) {
        logError(QStringLiteral("BEGIN"));
        return;
    }
    QSqlQuery preview(_db);
    bool ok = preview.exec(QStringLiteral(
        "UPDATE thread SET last_text = '', last_type = 0, last_sender = 0, "
        "last_name = '', last_recalled = 0, sync_cursor = MAX(sync_cursor, "
        "COALESCE((SELECT MAX(server_id) FROM message WHERE thread_id = thread.thread_id), 0))"));
    if (!ok)
        logError(preview);

    QSqlQuery remove(_db);
    if (ok && !remove.exec(QStringLiteral("DELETE FROM message"))) {
        logError(remove);
        ok = false;
    }

    if (ok)
        _db.commit();
    else
        _db.rollback();

    //"清除全部聊天记录"是用户主动的隐私操作：空闲页会被复用，但旧内容仍留在文件里，
    //提交后整理一次文件，删掉的数据不再有可恢复的副本
    if (ok) {
        QSqlQuery compact(_db);
        if (!compact.exec(QStringLiteral("VACUUM")))
            logError(compact);
        compact.exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)"));
    }
}

//最新一页：未回执的消息排在末尾（与内存里的排序规则一致），再整体反转成升序
//数据库从最新向前取够一页，返回给界面时按消息从早到晚排列。
QVector<StoredMessage> LocalStore::LoadNewest(qint64 thread_id, int limit, bool *has_more) const
{
    QVector<StoredMessage> messages;
    if (has_more)
        *has_more = false;
    if (!IsOpen() || thread_id <= 0 || limit <= 0)
        return messages;

    QSqlQuery query(_db);
    query.prepare(QStringLiteral("SELECT %1 FROM message WHERE thread_id = ? "
                                 "AND server_id IS NULL ORDER BY id DESC "
                                 "LIMIT ?")
            .arg(QString::fromLatin1(kMessageColumns)));
    query.addBindValue(thread_id);
    query.addBindValue(limit + 1);
    if (!query.exec()) {
        logError(query);
        return messages;
    }
    while (query.next())
        messages.push_back(readMessage(query)); //追加到这批消息。
    const int remaining = limit + 1 - static_cast<int>(messages.size());
    if (remaining > 0) {
        query.finish(); //结束当前结果的读取。
        query.prepare(QStringLiteral("SELECT %1 FROM message WHERE thread_id = ? "
                                     "AND server_id IS NOT NULL ORDER BY server_id DESC LIMIT ?")
                .arg(QString::fromLatin1(kMessageColumns)));
        query.addBindValue(thread_id);
        query.addBindValue(remaining);
        if (!query.exec()) {
            logError(query);
        }
        while (query.next())
            messages.push_back(readMessage(query)); //追加到这批消息。
    }
    if (messages.size() > limit) {
        messages.removeLast();
        if (has_more)
            *has_more = true;
    }
    std::reverse(messages.begin(), messages.end()); //把读取方向换成调用方需要的顺序。
    return messages;
}

QVector<StoredMessage> LocalStore::LoadPage(
    qint64 thread_id, qint64 anchor_id, int limit, bool older, bool *has_more) const
{
    QVector<StoredMessage> messages;
    *has_more = false;
    if (!IsOpen() || thread_id <= 0 || anchor_id < 0 || limit <= 0)
        return messages;

    const QString range = older ? QStringLiteral("server_id < ? ORDER BY server_id DESC")
                                : QStringLiteral("server_id > ? ORDER BY server_id");
    QSqlQuery query(_db);
    query.prepare(QStringLiteral("SELECT %1 FROM message WHERE thread_id = ? "
                                 "AND %2 LIMIT ?")
            .arg(QString::fromLatin1(kMessageColumns), range));
    query.addBindValue(thread_id);
    query.addBindValue(anchor_id);
    query.addBindValue(limit + 1);
    if (!query.exec()) {
        logError(query);
        return messages;
    }
    while (query.next())
        messages.push_back(readMessage(query)); //追加到这批消息。
    if (messages.size() > limit) {
        messages.removeLast();
        *has_more = true;
    }
    if (older)
        std::reverse(messages.begin(), messages.end()); //把读取方向换成调用方需要的顺序。
    return messages;
}

namespace {
QVector<MessageSearchHit> searchMessages(
    const QSqlDatabase &db, const QString &keyword, qint64 thread_id, int limit)
{
    QVector<MessageSearchHit> hits;
    const QString text = keyword.trimmed();
    if (!db.isOpen() || text.isEmpty() || limit <= 0)
        return hits;

    QString escaped = text;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('%'), QStringLiteral("\\%"));
    escaped.replace(QLatin1Char('_'), QStringLiteral("\\_"));
    const QString pattern = QLatin1Char('%') + escaped + QLatin1Char('%');

    //JOIN 只用于把会话类型与单聊对方带回来；消息字段仍按 readMessage 的顺序取
    QString cols = QString::fromLatin1(kMessageColumns);
    cols.replace(QStringLiteral(", "), QStringLiteral(", m."));
    cols.prepend(QStringLiteral("m."));
    QString sql = QStringLiteral("SELECT %1, t.thread_type, t.peer_uid "
                                 "FROM message m JOIN thread t ON t.thread_id = m.thread_id "
                                 "WHERE m.msg_type = 0 AND m.recalled = 0 "
                                 "AND m.content <> '' AND m.content LIKE ? ESCAPE '\\'")
                      .arg(cols);
    if (thread_id > 0)
        sql += QStringLiteral(" AND m.thread_id = ?");
    sql += QStringLiteral(" ORDER BY m.id DESC LIMIT ?");

    QSqlQuery query(db);
    query.prepare(sql);
    query.addBindValue(pattern);
    if (thread_id > 0)
        query.addBindValue(thread_id);
    query.addBindValue(limit);
    if (!query.exec()) {
        qCWarning(lcStore) << "[store] search failed" << query.lastError().text();
        return hits;
    }
    while (query.next()) {
        MessageSearchHit hit;
        hit.message = readMessage(query);
        hit.thread_type = query.value(kMessageColumnCount).toInt();
        hit.peer_uid = query.value(kMessageColumnCount + 1).toInt();
        hits.push_back(hit);
    }
    return hits;
}
}

QVector<MessageSearchHit> LocalStore::SearchMessages(
    const QString &keyword, qint64 thread_id, int limit) const
{
    //按当前账号已打开的库查询，thread_id 为零时不限制会话。
    return searchMessages(_db, keyword, thread_id, limit);
}

QVector<MessageSearchHit> LocalStore::SearchHistoryFile(
    const QString &path, const QString &keyword, qint64 threadId, int limit)
{
    QVector<MessageSearchHit> hits;
    if (path.isEmpty())
        return hits;
    const QString connectionName = QUuid::createUuid().toString();
    {
        auto db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_BUSY_TIMEOUT=1000"));
        db.setDatabaseName(path);
        if (db.open())
            hits = searchMessages(db, keyword, threadId, limit);
    }
    QSqlDatabase::removeDatabase(connectionName); //从 Qt 释放这个命名的数据库连接。
    return hits;
}
