#ifndef PROFILESERVICE_H
#define PROFILESERVICE_H

#include "core/singleton.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

//资料服务：本人资料、好友备注与标签、好友最新资料拉取
//与 FriendService 区分：那边管搜索与好友申请，这里管关系建立之后的资料编辑。
//只负责协议与结果翻译，成功后由 UserMgr 更新本地缓存，界面通过信号刷新。
class ProfileService : public QObject, public Singleton<ProfileService>
{
    Q_OBJECT

public:
    friend class Singleton<ProfileService>;
    ~ProfileService(); //停止请求等待并释放资料服务的连接。

    //修改本人资料；返回 false 表示当前连接不可用或上一次请求还没结束
    bool updateProfile(const QString &nick, int sex, const QString &desc);
    //修改好友备注与标签；空备注表示清除，空标签数组表示清空分组
    bool updateFriendRelation(int uid, const QString &remark, const QStringList &tags);
    //拉取好友最新昵称与签名；轻量只读请求，不占用在途标记，失败时静默
    void requestProfile(int uid);

signals:
    //本人资料保存结果，失败时 message 可直接展示
    void profileUpdated(bool ok, const QString &message);
    //好友备注与标签保存结果，成功时带回服务端确认后的值
    void remarkUpdated(
        bool ok, int uid, const QString &remark, const QStringList &tags, const QString &message);
    //好友最新资料已写入 UserMgr；界面据此重建资料页快照与聊天标题
    void profileLoaded(int uid);

private:
    ProfileService(); //把资料和备注更新回包接到各自的完成入口。
    void finishProfile(bool ok, const QString &message); //结束本人资料修改，停止等待并报告结果。
    //结束好友备注或标签保存，按 UID 通知当前资料页。
    void finishRemark(
        bool ok, int uid, const QString &remark, const QStringList &tags, const QString &message);

    bool _updating = false; //本人资料修改是否在途。
    bool _remarking = false; //好友备注和标签保存是否在途。
    int _pendingRemarkUid = 0; //在途备注请求的目标，超时时用它结束界面等待
    QString _pendingRemark; //还在等待确认的备注文字，成功后写入本地好友对象。
    QStringList _pendingTags; //提交给服务端的标签，成功后用来更新本地对象。
    QTimer _profileTimer; //超时保护，避免按钮一直停在保存中
    QTimer _remarkTimer; //备注保存超时后关闭这一行的等待状态。
};

#endif // PROFILESERVICE_H
