#ifndef GROUPSERVICE_H
#define GROUPSERVICE_H

#include "core/singleton.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

//群聊的协议入口：建群、群资料、群设置与成员管理。
//只负责组帧与回包归类；群数据统一落到 UserMgr，界面通过 bridge 读取。
class GroupService : public QObject, public Singleton<GroupService>
{
    Q_OBJECT

public:
    ~GroupService(); //释放在途的建群与群资料分页状态。
    //建群：name 为空时服务端用"群聊"，members 是勾选的好友 uid
    void CreateGroup(const QString &name, const QList<int> &members);
    void RequestGroupInfo(qint64 thread_id); //拉群资料与成员；同一个群在途时只发一次
    //修改群资料或群昵称，免打扰使用 SetMuted。
    void UpdateGroup(qint64 thread_id, const QString &action, const QString &value);
    void SetMuted(qint64 thread_id, bool muted); //同一群的免打扰修改只发一个在途请求。
    bool IsMutePending(qint64 thread_id) const; //等待确认期间保持上次成功保存的状态。
    //提交邀请名单，由服务端检查好友关系和可加入人数。
    void InviteMembers(qint64 thread_id, const QList<int> &members);
    //请求移出目标成员，是否可操作由服务端按角色判定。
    void RemoveMember(qint64 thread_id, int target);
    void SetAdmin(qint64 thread_id, int target, bool admin); //提交设置或取消管理员的请求。
    void LeaveGroup(qint64 thread_id); //当前账号退出群聊。服务端回包后再改本地会话状态。
    void DismissGroup(qint64 thread_id); //请求解散群聊。成功后仍可查看本机保存的消息。
    void TransferOwner(qint64 thread_id, int target); //把群主交给指定成员，等待服务端返回新角色。

signals:
    //建群结果。成功的 threadId 可用于进入新会话。
    void createFinished(bool ok, qint64 threadId, const QString &message);
    //群资料和全部成员页已经合并，资料页可以刷新。
    void infoLoaded(bool ok, qint64 threadId, const QString &message);
    //群设置请求结束。action 对应被编辑的字段。
    void updateFinished(bool ok, qint64 threadId, const QString &action, const QString &message);
    void mutePendingChanged(); //免打扰进入等待、收到回包或超时。
    //成员操作结束。页面据此取消忙碌并展示结果。
    void memberOpFinished(bool ok, qint64 threadId, const QString &action, const QString &message);
    void groupActivated(qint64 threadId); //服务端推来一个新群（被邀请/建群）：会话层据此拉一次历史
    //当前用户离开了群。dismissed 区分解散与被移出。
    void groupRemoved(qint64 threadId, bool dismissed);

private:
    friend class Singleton<GroupService>;
    GroupService(); //订阅建群、分页、设置和成员操作回包。

    //5009：把资料、成员数、系统消息分别落到 UserMgr
    void applyGroupChanged(const QJsonObject &data);
    //解析群系统消息，并交给消息容器按服务端消息号合并。
    void appendSystemMessage(qint64 thread_id, const QJsonObject &message);
    //带上页偏移和请求号，继续拉同一个群的成员。
    void requestGroupInfoPage(qint64 thread_id, int offset, qint64 request_id);
    //免打扰带请求号，迟到的回包不能结束下一次设置。
    void sendGroupUpdate(qint64 thread_id, const QString &action, const QString &value,
        qint64 request_id = 0);

    bool _creating = false; //一次只允许一个建群请求在途，避免回包串号
    int _createToken = 0; //超时回调用它丢弃过期的请求
    struct PendingGroupInfo {
        qint64 requestId; //本轮查询流水号，旧回包不能并到新查询。
        int offset = 0; //下一页成员的偏移。
        QJsonArray members; //本轮已经收到的成员页。
    };
    QHash<qint64, PendingGroupInfo> _pending_info; //按会话号保存正在收集的群资料。
    qint64 _next_info_request = 0; //生成群资料请求号。
    QHash<qint64, qint64> _pending_mutes; //按群记录在途修改的请求号。
    qint64 _next_mute_request = 0; //区分前一次修改的回包和超时处理。
};

#endif // GROUPSERVICE_H
