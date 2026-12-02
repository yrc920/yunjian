#include "userdata.h"

#include "protocol/Protocol.h"

#include <QString>

//集中处理少量资料模型需要的判定和构造。业务关系由 UserMgr 和服务端维护。

bool FriendInfo::isAccountClosed() const
{
    //注销账号以包含 UID 的专用名称标记，不能用普通昵称判断。
    return _name == QString::fromStdString(ClosedAccountName(_uid));
}

SearchInfo::SearchInfo(
    int uid, QString name, QString nick, QString desc, int sex, QString icon, int relation)
    : _uid(uid), _relation(relation), _name(name), _nick(nick), _desc(desc), _sex(sex), _icon(icon)
{
}

AddFriendApply::AddFriendApply(
    int from_uid, QString name, QString desc, QString icon, QString nick, int sex)
    : _from_uid(from_uid), _name(name), _desc(desc), _icon(icon), _nick(nick), _sex(sex)
{
}
