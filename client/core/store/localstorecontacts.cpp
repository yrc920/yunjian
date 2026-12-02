#include "localstore.h"

#include <QHash>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QVector>

//联系人和群资料是客户端缓存。把一组标签或一页成员写入时尽量保持同一份快照。

void LocalStore::SaveFriend(const StoredFriend &item)
{
    if (!IsOpen() || item.uid <= 0)
        return;
    QSqlQuery query(_db);
    //把本次收到的数据写入好友关系。
    query.prepare(QStringLiteral(
        "INSERT INTO friend(uid, name, nick, remark, icon, sex, signature, is_friend, added_at) "
        "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(uid) DO UPDATE SET "
        "name = excluded.name, nick = excluded.nick, remark = excluded.remark, "
        "icon = excluded.icon, sex = excluded.sex, signature = excluded.signature, "
        "is_friend = excluded.is_friend"));
    query.addBindValue(item.uid);
    query.addBindValue(textValue(item.name));
    query.addBindValue(textValue(item.nick));
    query.addBindValue(textValue(item.remark));
    query.addBindValue(textValue(item.icon));
    query.addBindValue(item.sex);
    query.addBindValue(textValue(item.signature));
    query.addBindValue(item.is_friend ? 1 : 0);
    query.addBindValue(item.added_at);
    if (!query.exec())
        logError(query);
}

void LocalStore::SaveFriends(const QVector<StoredFriend> &items)
{
    if (!IsOpen() || items.isEmpty())
        return;
    if (!_db.transaction()) {
        logError(QStringLiteral("BEGIN"));
        return;
    }
    QSqlQuery clear(_db);
    bool ok = true;
    for (const StoredFriend &item : items) {
        SaveFriend(item);
        clear.prepare(QStringLiteral("DELETE FROM friend_tag WHERE uid = ?"));
        clear.addBindValue(item.uid);
        if (!clear.exec()) {
            logError(clear);
            ok = false;
            break;
        }
        QSqlQuery tag(_db);
        tag.prepare(QStringLiteral("INSERT OR IGNORE INTO friend_tag(uid, tag) VALUES(?, ?)"));
        for (const QString &value : item.tags) {
            if (value.isEmpty())
                continue;
            tag.bindValue(0, item.uid);
            tag.bindValue(1, textValue(value));
            if (!tag.exec()) {
                logError(tag);
                ok = false;
                break;
            }
        }
        if (!ok)
            break;
    }
    if (ok)
        _db.commit();
    else
        _db.rollback();
}

void LocalStore::SetFriendActive(int uid, bool active)
{
    if (!IsOpen() || uid <= 0)
        return;
    QSqlQuery query(_db);
    //写回好友关系，只修改条件命中的记录。
    query.prepare(QStringLiteral("UPDATE friend SET is_friend = ? WHERE uid = ?"));
    query.addBindValue(active ? 1 : 0);
    query.addBindValue(uid);
    if (!query.exec())
        logError(query);
}

void LocalStore::SaveFriendTags(int uid, const QStringList &tags)
{
    if (!IsOpen() || uid <= 0)
        return;

    //旧标签的删除和新标签的写入必须一起提交。
    if (!_db.transaction()) {
        logError(QStringLiteral("BEGIN"));
        return;
    }

    QSqlQuery clear(_db);
    clear.prepare(QStringLiteral("DELETE FROM friend_tag WHERE uid = ?"));
    clear.addBindValue(uid);
    bool ok = clear.exec();
    if (!ok)
        logError(clear);

    QSqlQuery insert(_db);
    insert.prepare(QStringLiteral("INSERT OR IGNORE INTO friend_tag(uid, tag) VALUES(?, ?)"));
    for (const QString &value : tags) {
        if (!ok)
            break;
        if (value.isEmpty())
            continue;

        insert.bindValue(0, uid);
        insert.bindValue(1, textValue(value));
        if (!insert.exec()) {
            logError(insert);
            ok = false;
        }
    }

    if (ok)
        _db.commit();
    else
        _db.rollback();
}

QVector<StoredFriend> LocalStore::LoadFriends() const
{
    QVector<StoredFriend> friends;
    if (!IsOpen())
        return friends;

    QHash<int, QStringList> tags;
    {
        QSqlQuery query(_db);
        if (query.exec(QStringLiteral("SELECT uid, tag FROM friend_tag ORDER BY uid, tag"))) {
            while (query.next())
                //第一列是 UID，第二列是标签，按联系人把多行归在一起。
                tags[query.value(0).toInt()].append(query.value(1).toString());
        }
    }

    QSqlQuery query(_db);
    if (!query.exec(QStringLiteral(
            "SELECT uid, name, nick, remark, icon, sex, signature, is_friend, added_at "
            "FROM friend ORDER BY added_at, uid"))) {
        logError(query);
        return friends;
    }
    while (query.next()) {
        StoredFriend item;
        item.uid = query.value(0).toInt();
        item.name = query.value(1).toString();
        item.nick = query.value(2).toString();
        item.remark = query.value(3).toString();
        item.icon = query.value(4).toString();
        item.sex = query.value(5).toInt();
        item.signature = query.value(6).toString();
        item.is_friend = query.value(7).toBool();
        item.added_at = query.value(8).toLongLong();
        item.tags = tags.value(item.uid);
        friends.push_back(item);
    }
    return friends;
}

void LocalStore::SaveGroup(const StoredGroup &item)
{
    if (!IsOpen() || item.thread_id <= 0)
        return;
    EnsureThread(item.thread_id, 2, 0);
    QSqlQuery query(_db);
    //把本次收到的数据写入本机群资料。
    query.prepare(QStringLiteral(
        "INSERT INTO grp(thread_id, name, notice, owner_id, my_role, my_nick, muted, "
        "left_state, member_count, created_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(thread_id) DO UPDATE SET "
        "name = excluded.name, notice = excluded.notice, owner_id = excluded.owner_id, "
        "my_role = excluded.my_role, my_nick = excluded.my_nick, muted = excluded.muted, "
        "left_state = excluded.left_state, member_count = excluded.member_count, "
        "created_at = excluded.created_at"));
    query.addBindValue(item.thread_id);
    query.addBindValue(textValue(item.name));
    query.addBindValue(textValue(item.notice));
    query.addBindValue(item.owner_id);
    query.addBindValue(item.my_role);
    query.addBindValue(textValue(item.my_nick));
    query.addBindValue(item.muted ? 1 : 0);
    query.addBindValue(item.left_state);
    query.addBindValue(item.member_count);
    query.addBindValue(item.created_at);
    if (!query.exec())
        logError(query);
}

QVector<StoredGroup> LocalStore::LoadGroups() const
{
    QVector<StoredGroup> groups;
    if (!IsOpen())
        return groups;
    QSqlQuery query(_db);
    if (!query.exec(QStringLiteral(
            "SELECT thread_id, name, notice, owner_id, my_role, my_nick, muted, "
            "left_state, member_count, created_at FROM grp ORDER BY created_at, thread_id"))) {
        logError(query);
        return groups;
    }
    while (query.next()) {
        StoredGroup item;
        item.thread_id = query.value(0).toLongLong();
        item.name = query.value(1).toString();
        item.notice = query.value(2).toString();
        item.owner_id = query.value(3).toInt();
        item.my_role = query.value(4).toInt();
        item.my_nick = query.value(5).toString(); //缓存当前账号在群里的昵称。
        item.muted = query.value(6).toBool();
        item.left_state = query.value(7).toInt(); //存群的离开状态，离开后本机记录仍能打开。
        item.member_count = query.value(8).toInt(); //保存服务端给出的成员总数。
        item.created_at = query.value(9).toLongLong(); //读取落库的时间戳，界面显示时再做格式化。
        groups.push_back(item); //追加到群资料。
    }
    return groups;
}

void LocalStore::SaveMembers(qint64 thread_id, const QVector<StoredMember> &members)
{
    if (!IsOpen() || thread_id <= 0)
        return;
    if (!_db.transaction()) {
        logError(QStringLiteral("BEGIN"));
        return;
    }
    QSqlQuery clear(_db);
    clear.prepare(QStringLiteral("DELETE FROM group_member WHERE thread_id = ?"));
    clear.addBindValue(thread_id);
    bool ok = clear.exec();
    if (!ok)
        logError(clear);

    QSqlQuery insert(_db);
    insert.prepare(QStringLiteral(
        "INSERT INTO group_member(thread_id, uid, role, group_nick, joined_at, "
        "name, nick, icon, sex) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(thread_id, uid) DO UPDATE SET "
        "role = excluded.role, group_nick = excluded.group_nick, name = excluded.name, "
        "nick = excluded.nick, icon = excluded.icon, sex = excluded.sex"));
    for (const StoredMember &member : members) {
        if (!ok || member.uid <= 0)
            continue;
        insert.bindValue(0, thread_id);
        insert.bindValue(1, member.uid);
        insert.bindValue(2, member.role);
        insert.bindValue(3, textValue(member.group_nick));
        insert.bindValue(4, member.joined_at);
        insert.bindValue(5, textValue(member.name));
        insert.bindValue(6, textValue(member.nick));
        insert.bindValue(7, textValue(member.icon));
        insert.bindValue(8, member.sex);
        if (!insert.exec()) {
            logError(insert);
            ok = false;
        }
    }
    if (ok)
        _db.commit();
    else
        _db.rollback();
}

void LocalStore::SaveMember(const StoredMember &member)
{
    if (!IsOpen() || member.thread_id <= 0 || member.uid <= 0)
        return;
    QSqlQuery insert(_db);
    insert.prepare(QStringLiteral(
        "INSERT INTO group_member(thread_id, uid, role, group_nick, joined_at, "
        "name, nick, icon, sex) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(thread_id, uid) DO UPDATE SET "
        "role = excluded.role, group_nick = excluded.group_nick, name = excluded.name, "
        "nick = excluded.nick, icon = excluded.icon, sex = excluded.sex"));
    insert.addBindValue(member.thread_id);
    insert.addBindValue(member.uid);
    insert.addBindValue(member.role);
    insert.addBindValue(textValue(member.group_nick));
    insert.addBindValue(member.joined_at);
    insert.addBindValue(textValue(member.name));
    insert.addBindValue(textValue(member.nick));
    insert.addBindValue(textValue(member.icon));
    insert.addBindValue(member.sex);
    if (!insert.exec())
        logError(insert);
}

QVector<StoredMember> LocalStore::LoadMembers() const
{
    QVector<StoredMember> members;
    if (!IsOpen())
        return members;
    QSqlQuery query(_db);
    if (!query.exec(QStringLiteral(
            "SELECT thread_id, uid, role, group_nick, joined_at, name, nick, icon, sex "
            "FROM group_member ORDER BY thread_id, uid"))) {
        logError(query);
        return members;
    }
    while (query.next()) {
        StoredMember member;
        member.thread_id = query.value(0).toLongLong();
        member.uid = query.value(1).toInt();
        member.role = query.value(2).toInt();
        member.group_nick = query.value(3).toString();
        member.joined_at = query.value(4).toLongLong();
        member.name = query.value(5).toString();
        member.nick = query.value(6).toString();
        member.icon = query.value(7).toString();
        member.sex = query.value(8).toInt();
        members.push_back(member); //追加到群成员列表。
    }
    return members;
}
