#ifndef FRIENDSERVICE_H
#define FRIENDSERVICE_H

#include "core/singleton.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

//好友关系服务：搜索用户、发起申请、通过申请
//只负责协议与结果翻译，界面通过信号拿到数据。
class FriendService : public QObject, public Singleton<FriendService>
{
    Q_OBJECT

public:
    friend class Singleton<FriendService>;
    ~FriendService(); //关闭搜索和申请使用的超时定时器。

    bool searchUser(const QString &query); //query 纯数字按 uid 查，否则按用户名查
    //发出好友申请；tags 是申请方给对方打的分组，通过后直接生效
    bool applyFriend(
        int touid, const QString &applyName, const QString &backName, const QStringList &tags);
    //同意对方的申请，并保存自己为对方填写的备注和标签。
    void authFriend(int touid, const QString &backName, const QStringList &tags);
    //删除自己这一侧的好友关系。服务端保留对方的记录，也不主动通知对方。
    void deleteFriend(int touid);

signals:
    //报告搜索到的用户和双方关系，浮层据此选择后续操作。
    void userFound(int uid, const QString &name, const QString &nick, const QString &desc,
        const QString &icon, int sex, int relation);
    void searchFailed(const QString &message); //未找到或搜索失败时，让浮层退出等待状态。
    //申请回执：服务端确认写入 friend_apply 后成功，否则带上可展示的原因
    void applyFinished(bool ok, const QString &message);

private:
    FriendService(); //注册搜索和申请回包，同时建立超时兜底。
    void finishApply(bool ok, const QString &message); //统一收束申请请求，停止计时并通知调用方。

    bool _searching = false; //是否还有一个搜索请求在途。
    bool _applying = false; //是否正在等待申请回包。
    QTimer _searchTimer; //搜索超时保护，避免浮层一直停在「正在搜索」
    QTimer _applyTimer; //申请超时保护，避免按钮永远停在「发送中」
};

#endif // FRIENDSERVICE_H
