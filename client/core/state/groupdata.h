#pragma once

#include "chatdata.h"

#include <memory>
#include <QMap>
#include <QString>
#include <utility>

//群成员：账号资料来自服务端 user 表，群昵称只在这个群里生效

//群资料和成员显示名共用同一份对象；聊天窗口的数据由群下的消息容器持有。

struct GroupMember {
    GroupMember() = default;
    GroupMember(int uid, QString name, QString nick, QString icon, int sex, int role,
        QString group_nick, qint64 joined_at = 0)
        : _uid(uid), _name(std::move(name)), _nick(std::move(nick)), _icon(std::move(icon)),
          _sex(sex), _role(role), _group_nick(std::move(group_nick)), _joined_at(joined_at)
    {
    }

    int _uid = 0;
    QString _name;
    QString _nick;
    QString _icon;
    int _sex = 0;
    int _role = static_cast<int>(GroupRole::Member);
    QString _group_nick;
    qint64 _joined_at = 0;

    bool IsOwner() const { return _role == static_cast<int>(GroupRole::Owner); }
    bool IsAdmin() const { return _role >= static_cast<int>(GroupRole::Admin); }
};

//一个群会话：群资料、我在这个群的角色与设置、成员索引，以及与其他会话一致的消息容器
struct GroupInfo {
    explicit GroupInfo(qint64 thread_id = 0)
        : _thread_id(thread_id), _chat_thread(std::make_shared<ChatThreadData>(thread_id))
    {
    }

    qint64 _thread_id = 0;
    QString _name;
    QString _notice;
    QString _icon; //群头像资源名，空表示用名字回退
    int _icon_owner = 0; //群头像上传者 uid，下载时按它定位目录
    QString _my_nick; //我在本群的昵称，空表示用账号昵称
    int _owner_id = 0;
    int _my_role = static_cast<int>(GroupRole::Member);
    bool _muted = false;
    //离开状态：0 正常 / 1 被移出 / 2 群已解散 / 3 已不在该群（离线期间变化，原因未知）
    int _left_state = 0;
    int _member_count = 0;
    qint64 _created_at = 0;
    qint64 _last_time = 0; //服务端下发的最后活动时间，历史拉回前用于首屏排序
    int _unread = 0;
    bool _at_me = false; //未读里有没有 @我，会话行据此显示"[有人@我]"
    QMap<int, GroupMember> _member_map; //uid -> 成员资料，消息气泡按它取名字与头像
    std::shared_ptr<ChatThreadData> _chat_thread;

    bool IsOwner() const { return _my_role == static_cast<int>(GroupRole::Owner); }
    bool IsAdmin() const { return _my_role >= static_cast<int>(GroupRole::Admin); }
    const GroupMember *Member(int uid) const
    {
        const auto it = _member_map.constFind(uid); //准备it，下面的处理使用这个值。
        return it == _member_map.constEnd() ? nullptr : &it.value();
    }
};
