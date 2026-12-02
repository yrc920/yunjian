#pragma once

#include "chatdata.h"

#include <memory>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <utility>
#include <vector>

//用户数据结构

//登录资料、好友对象和申请回包各有用途。好友对象会保留本机备注、标签和消息容器。

class SearchInfo
{
public:
    SearchInfo(int uid, QString name, QString nick, QString desc, int sex, QString icon,
        int relation = -1);

    int _uid; //用户ID
    //服务端给出的关系：0 陌生人, 1 互为好友, 2 我已申请, 3 对方申请我, 4 单向(被删过)
    int _relation = -1;
    QString _name; //用户名
    QString _nick; //用户昵称
    QString _desc; //用户描述
    int _sex; //用户性别
    QString _icon; //用户头像URL
};

//加好友的申请数据结构
class AddFriendApply
{
public:
    AddFriendApply(int from_uid, QString name, QString desc, QString icon, QString nick, int sex);
    int _from_uid;
    QString _name;
    QString _desc;
    QString _icon;
    QString _nick;
    int _sex;
};

//好友申请信息数据结构
//_direction 区分方向：0 别人申请我，1 我申请别人；两边都显示在「新的朋友」里
struct ApplyInfo {
    ApplyInfo(int uid, QString name, QString desc, QString icon, QString nick, int sex, int status,
        int direction = 0, long long id = 0)
        : _uid(uid), _name(name), _desc(desc), _icon(icon), _nick(nick), _sex(sex), _status(status),
          _direction(direction), _id(id)
    {
    }

    ApplyInfo(std::shared_ptr<AddFriendApply> addinfo)
        : _uid(addinfo->_from_uid), _name(addinfo->_name), _desc(addinfo->_desc),
          _icon(addinfo->_icon), _nick(addinfo->_nick), _sex(addinfo->_sex), _status(0),
          _direction(0)
    {
    }

    //替换申请条目使用的头像来源。
    void SetIcon(QString head) { _icon = head; }

    int _uid;
    QString _name;
    QString _desc;
    QString _icon;
    QString _nick;
    int _sex;
    int _status;
    int _direction = 0;
    long long _id = 0; //friend_apply 自增ID：列表按它倒序，越新越靠上
};

struct TextChatData;

//用户认证信息数据结构
struct AuthInfo {
    AuthInfo(int uid, QString name, QString nick, QString icon, int sex, qint64 thread_id = 0,
        qint64 message_id = 0, QString welcome_msg_id = {})
        : _uid(uid), _name(name), _nick(nick), _icon(icon), _sex(sex), _thread_id(thread_id),
          _message_id(message_id), _welcome_msg_id(std::move(welcome_msg_id))
    {
    }

    int _uid;
    QString _name;
    QString _nick;
    QString _icon;
    int _sex;
    qint64 _thread_id = 0; //两人共用的单聊会话ID, 0 表示尚未建立
    qint64 _message_id = 0; //欢迎消息中的最后一条, 便于定位
    QString _welcome_msg_id; //欢迎消息的客户端ID前缀
    QString _back; //我当初给对方设的备注，通过申请后由服务端回传
    QStringList _tags; //我当初给对方选的分组，通过申请后一并生效
    std::vector<std::shared_ptr<TextChatData>> _welcome_msgs; //通过申请时写入的两条欢迎消息
};

//用户认证响应数据结构
struct AuthRsp {
    AuthRsp(int peer_uid, QString peer_name, QString peer_nick, QString peer_icon, int peer_sex,
        qint64 thread_id = 0, qint64 message_id = 0, QString welcome_msg_id = {})
        : _uid(peer_uid), _name(peer_name), _nick(peer_nick), _icon(peer_icon), _sex(peer_sex),
          _thread_id(thread_id), _message_id(message_id), _welcome_msg_id(std::move(welcome_msg_id))
    {
    }

    int _uid;
    QString _name;
    QString _nick;
    QString _icon;
    int _sex;
    qint64 _thread_id = 0;
    qint64 _message_id = 0;
    QString _welcome_msg_id;
    QString _back; //同意时自己给对方设的备注
    QStringList _tags; //同意时自己给对方设的分组，当前弹层不选，保持为空
    std::vector<std::shared_ptr<TextChatData>> _welcome_msgs;
};

struct FriendInfo {
    bool isAccountClosed() const;
    FriendInfo(int uid, QString name, QString nick, QString icon, int sex, QString desc,
        QString back, QString last_msg = "")
        : _uid(uid), _name(name), _nick(nick), _icon(icon), _sex(sex), _desc(desc), _back(back),
          _last_msg(last_msg), _chat_thread(std::make_shared<ChatThreadData>())
    {
    }

    FriendInfo(std::shared_ptr<AuthInfo> auth_info)
        : _uid(auth_info->_uid), _nick(auth_info->_nick), _icon(auth_info->_icon),
          _name(auth_info->_name), _sex(auth_info->_sex), _back(auth_info->_back),
          _tags(auth_info->_tags),
          _chat_thread(std::make_shared<ChatThreadData>(auth_info->_thread_id))
    {
        //好友关系建立时也要把回包附带的欢迎消息装进该会话。
        _chat_thread->_chat_msgs = auth_info->_welcome_msgs;
    }

    FriendInfo(std::shared_ptr<AuthRsp> auth_rsp)
        : _uid(auth_rsp->_uid), _nick(auth_rsp->_nick), _icon(auth_rsp->_icon),
          _name(auth_rsp->_name), _sex(auth_rsp->_sex), _back(auth_rsp->_back),
          _tags(auth_rsp->_tags),
          _chat_thread(std::make_shared<ChatThreadData>(auth_rsp->_thread_id))
    {
        //好友关系建立时也要把回包附带的欢迎消息装进该会话。
        _chat_thread->_chat_msgs = auth_rsp->_welcome_msgs;
    }

    int _uid;
    QString _name;
    QString _nick;
    QString _icon;
    int _sex;
    QString _desc;
    QString _back;
    QStringList _tags; //自己给这个好友打的分组标签，只在本地视角使用
    QString _last_msg;
    //会话最后活动时间（UNIX 秒），登录首屏排序用；历史拉回后以最后一条消息时间为准
    qint64 _last_time = 0;
    //是否仍在好友关系里：删好友后置 false，对象与历史保留，会话列表仍能看到
    bool _is_friend = true;
    std::shared_ptr<ChatThreadData> _chat_thread;
};

//好友信息数据结构
struct UserInfo {
    UserInfo(int uid, QString name, QString nick, QString icon, int sex, QString last_msg = "")
        : _uid(uid), _name(name), _nick(nick), _icon(icon), _sex(sex), _last_msg(last_msg)
    {
    }

    UserInfo(std::shared_ptr<AuthInfo> auth)
        : _uid(auth->_uid), _name(auth->_name), _nick(auth->_nick), _icon(auth->_icon),
          _sex(auth->_sex), _last_msg("")
    {
    }

    UserInfo(int uid, QString name, QString icon)
        : _uid(uid), _name(name), _nick(_name), _icon(icon), _sex(0), _last_msg("")
    {
    }

    UserInfo(std::shared_ptr<AuthRsp> auth)
        : _uid(auth->_uid), _name(auth->_name), _nick(auth->_nick), _icon(auth->_icon),
          _sex(auth->_sex), _last_msg("")
    {
    }

    UserInfo(std::shared_ptr<SearchInfo> search_info)
        : _uid(search_info->_uid), _name(search_info->_name), _nick(search_info->_nick),
          _icon(search_info->_icon), _sex(search_info->_sex), _last_msg("")
    {
    }

    UserInfo(std::shared_ptr<FriendInfo> friend_info)
        : _uid(friend_info->_uid), _name(friend_info->_name), _nick(friend_info->_nick),
          _icon(friend_info->_icon), _sex(friend_info->_sex), _last_msg("")
    {
        //从好友对象构造快照时，带上已有的消息引用。
        _chat_msgs = friend_info->_chat_thread->_chat_msgs;
    }

    int _uid;
    QString _name;
    QString _nick;
    QString _icon;
    int _sex;
    QString _desc; //个性签名，登录时由服务端下发，本人修改后同步更新
    QString _last_msg;
    std::vector<std::shared_ptr<TextChatData>> _chat_msgs;
};

//界面统一显示名：备注 > 昵称 > 用户名
//备注只在自己这一侧生效；昵称为空时回落到用户名，避免用户清空昵称后列表出现空白
inline QString DisplayName(const QString &remark, const QString &nick, const QString &name)
{
    if (!remark.isEmpty())
        return remark;
    return nick.isEmpty() ? name : nick;
}

Q_DECLARE_METATYPE(std::shared_ptr<SearchInfo>)
Q_DECLARE_METATYPE(std::shared_ptr<AddFriendApply>)
Q_DECLARE_METATYPE(std::shared_ptr<AuthInfo>)
Q_DECLARE_METATYPE(std::shared_ptr<AuthRsp>)
