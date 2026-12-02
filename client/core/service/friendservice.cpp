#include "friendservice.h"

#include "core/state/userdata.h"
#include "core/state/usermgr.h"
#include "network/types.h"
#include "network/tcpmgr.h"
#include "protocol/Protocol.h"

#include <memory>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTimer>

//好友搜索和申请各有独立的等待状态。超时与收到回包都从同一个出口恢复界面。

FriendService::FriendService()
{
    //搜索没有回包时也要解锁，否则下一次搜索会被 _searching 永久挡住
    _searchTimer.setSingleShot(true);
    _searchTimer.setInterval(8000);
    connect(&_searchTimer, &QTimer::timeout, this, [this] {
        if (!_searching)
            return;
        _searching = false;
        emit searchFailed(QStringLiteral("搜索超时，请检查网络后重试"));
    });

    _applyTimer.setSingleShot(true); //申请同样要能超时退出，否则浮层会一直显示「发送中」
    _applyTimer.setInterval(10000);
    connect(&_applyTimer, &QTimer::timeout, this, [this] {
        //仍有任务在途，本次调用无需重复提交。
        if (_applying)
            finishApply(false, QStringLiteral("发送超时，请稍后到「新的朋友」确认"));
    });

    //搜索结果由 TcpMgr 解析成 SearchInfo，这里只负责转成界面能用的字段
    connect(TcpMgr::GetInstance().get(), &TcpMgr::sig_user_search, this,
        [this](std::shared_ptr<SearchInfo> info) {
            if (!_searching)
                return;
            _searching = false;
            _searchTimer.stop();
            if (!info || info->_uid <= 0) {
                emit searchFailed(QStringLiteral("没有找到这个用户"));
                return;
            }
            emit userFound(info->_uid, info->_name, info->_nick, info->_desc, info->_icon,
                info->_sex, info->_relation);
        });
    //把断开事件交给会话层。
    connect(TcpMgr::GetInstance().get(), &TcpMgr::sig_connection_closed, this, [this] {
        if (!_searching)
            return;
        _searching = false;
        _searchTimer.stop();
        emit searchFailed(QStringLiteral("连接已断开，请重新登录后再试"));
    });

    //申请回执：0 表示服务端已写入申请记录，其它错误码统一按失败提示
    connect(TcpMgr::GetInstance().get(), &TcpMgr::sig_add_friend_rsp, this,
        [this](const QJsonObject &data) {
            if (!_applying)
                return;
            const int error =
                data.value("error").toInt(static_cast<int>(TransportError::InvalidJson));
            if (error == ErrorCodes::AccountClosed) {
                UserMgr::GetInstance()->MarkFriendAccountClosed(data.value("touid").toInt());
                finishApply(false, QStringLiteral("对方账号已注销，无法发送好友申请"));
                return;
            }
            finishApply(error == ErrorCodes::Success,
                error == ErrorCodes::Success ? QString()
                                             : QStringLiteral("申请没有发出去，请稍后再试"));
        });
    //把断开事件交给会话层。
    connect(TcpMgr::GetInstance().get(), &TcpMgr::sig_connection_closed, this, [this] {
        //仍有任务在途，本次调用无需重复提交。
        if (_applying)
            finishApply(false, QStringLiteral("连接已断开，申请没有发出"));
    });
}

//统一结束一次申请：停表、放开重试，并把结果交给界面
void FriendService::finishApply(bool ok, const QString &message)
{
    _applying = false; //停止等待申请回执，清除请求标志，再通知搜索浮层。
    _applyTimer.stop();
    emit applyFinished(ok, message);
}

FriendService::~FriendService()
{
}

//搜索用户：纯数字按 uid 查，其它按用户名查
bool FriendService::searchUser(const QString &query)
{
    const QString text = query.trimmed();
    if (text.isEmpty() || _searching)
        return false;
    _searching = true;
    _searchTimer.start();

    QJsonObject body;
    body["uid"] = text; //服务端按内容判断：纯数字当 uid，否则当用户名

    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_SEARCH_USER_REQ, QJsonDocument(body).toJson(QJsonDocument::Compact));
    return true;
}

//发起好友申请：applyname 是申请留言（默认欢迎语），bakname 是给对方设的备注，
//tags 是给对方打的分组；三者都会随申请一起保存
bool FriendService::applyFriend(
    int touid, const QString &applyName, const QString &backName, const QStringList &tags)
{
    if (touid <= 0 || _applying)
        return false;
    _applying = true;
    _applyTimer.start();

    QJsonObject body;
    body["uid"] = UserMgr::GetInstance()->GetUid();
    body["applyname"] = applyName;
    body["bakname"] = backName;
    body["touid"] = touid;
    QJsonArray tag_array;
    for (const auto &tag : tags)
        tag_array.append(tag);
    body["tags"] = tag_array;

    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_ADD_FRIEND_REQ, QJsonDocument(body).toJson(QJsonDocument::Compact));
    return true;
}

//删除好友：只发对方 uid，是否真有关系由服务端判断
void FriendService::deleteFriend(int touid)
{
    QJsonObject body;
    body["touid"] = touid;

    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_DELETE_FRIEND_REQ, QJsonDocument(body).toJson(QJsonDocument::Compact));
}

//同意对方的申请：back 是给对方设置的备注名，tags 是自己这边的分组，直接写好友库
void FriendService::authFriend(int touid, const QString &backName, const QStringList &tags)
{
    const int myUid = UserMgr::GetInstance()->GetUid();

    QJsonObject body;
    body["fromuid"] = myUid;
    body["touid"] = touid;
    body["back"] = backName;
    body["tags"] = QJsonArray::fromStringList(tags);

    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_AUTH_FRIEND_REQ, QJsonDocument(body).toJson(QJsonDocument::Compact));
}
