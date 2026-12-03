#include "groupservice.h"

#include "core/state/chatdata.h"
#include "core/state/usermgr.h"
#include "fileservice.h"
#include "network/types.h"
#include "network/tcpmgr.h"
#include "protocol/Protocol.h"

#include <memory>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <utility>

//建群、群资料分页和群事件共用这层协议入口；收到完整结果后再更新状态模型。

namespace {
//服务端下发的一份群消息：系统消息与普通文本共用字段名，这里只挑系统消息需要的
std::shared_ptr<TextChatData> buildSystemMessage(qint64 thread_id, const QJsonObject &item)
{
    const qint64 messageId = item.value("message_id").toVariant().toLongLong();
    if (messageId <= 0)
        return {};
    auto message = std::make_shared<TextChatData>(item.value("msgid").toString(),
        item.value("content").toString(), item.value("fromuid").toInt(), 0, messageId, thread_id,
        ChatMessageStatus::Sent);
    message->_msg_type = ChatMsgType::System;
    message->_time = item.value("time").toVariant().toLongLong();
    return message;
}
}

GroupService::GroupService()
{
    auto *tcp = TcpMgr::GetInstance().get();
    connect(UserMgr::GetInstance().get(), &UserMgr::SessionCleared, this, [this] {
        //请求只能更新发起它的账号。清空后，未执行的超时回调也会直接退出。
        _pending_info.clear();
        if (_pending_mutes.isEmpty())
            return;
        _pending_mutes.clear();
        emit mutePendingChanged();
    });

    connect(tcp, &TcpMgr::sig_group_created, this, [this](const QJsonObject &data) {
        _creating = false;
        const int error = data.value("error").toInt(1);
        const qint64 threadId = data.value("thread_id").toVariant().toLongLong();
        if (error != 0) {
            emit createFinished(
                false, 0, data.value("message").toString(QStringLiteral("建群失败")));
            return;
        }

        //建群回包已经带完整资料与成员，直接落库，不再多拉一次 5003
        const QJsonObject group = data.value("group").toObject();
        QJsonObject thread;
        thread["thread_id"] = QJsonValue::fromVariant(threadId);
        thread["thread_type"] = static_cast<int>(ThreadType::Group);
        thread["group_name"] = group.value("name").toString();
        thread["owner"] = group.value("owner").toInt();
        thread["member_count"] = group.value("member_count").toInt();
        thread["my_role"] = group.value("my_role").toInt();
        thread["muted"] = group.value("muted").toBool();
        thread["time"] = static_cast<double>(QDateTime::currentSecsSinceEpoch());
        auto *mgr = UserMgr::GetInstance().get();
        mgr->UpsertGroupThread(thread);
        mgr->ApplyGroupProfile(group);
        mgr->SetGroupMembers(threadId, data.value("members").toArray());
        emit createFinished(true, threadId, QString());
        emit groupActivated(threadId);
    });

    connect(tcp, &TcpMgr::sig_group_info, this, [this](const QJsonObject &data) {
        const qint64 threadId = data.value("thread_id").toVariant().toLongLong();
        auto pending = _pending_info.find(threadId);
        if (pending == _pending_info.end() ||
            (data.contains("request_id") &&
                pending->requestId != data.value("request_id").toInteger()) ||
            pending->offset != data.value("offset").toInt())
            return;
        if (data.value("error").toInt(1) != 0) {
            _pending_info.erase(pending);
            emit infoLoaded(false, threadId, QStringLiteral("群资料加载失败"));
            return;
        }
        for (const auto &member : data.value("members").toArray())
            pending->members.append(member);
        const int next = data.value("next_offset").toInt();
        if (next > pending->offset) {
            pending->offset = next;
            requestGroupInfoPage(threadId, next, pending->requestId);
            return;
        }
        const auto members = std::move(pending->members);
        _pending_info.erase(pending);
        auto *mgr = UserMgr::GetInstance().get();
        const bool known = mgr->GetGroup(threadId) != nullptr;
        mgr->ApplyGroupProfile(data.value("group").toObject());
        mgr->SetGroupMembers(threadId, members);
        emit infoLoaded(true, threadId, QString());
        //第一次拿到这个群（被邀请后补拉）：让会话层把历史与首条系统消息拉回来
        if (!known)
            emit groupActivated(threadId);
    });

    connect(tcp, &TcpMgr::sig_group_updated, this, [this](const QJsonObject &data) {
        const qint64 threadId = data.value("thread_id").toVariant().toLongLong();
        const QString action = data.value("action").toString();
        if (action == QStringLiteral("mute")) {
            const auto requestId = data.value("request_id").toInteger();
            if (requestId <= 0 || _pending_mutes.value(threadId) != requestId)
                return;
            _pending_mutes.remove(threadId);
            const bool ok = data.value("error").toInt(1) == ErrorCodes::Success;
            if (ok)
                UserMgr::GetInstance()->SetGroupMuted(
                    threadId, data.value("value").toString() == QStringLiteral("1"));
            emit mutePendingChanged();
            const QString message = ok ? QString() : data.value("message").toString(
                tr("未能更改消息免打扰，请重试。"));
            emit updateFinished(ok, threadId, action, message);
            return;
        }
        if (data.value("error").toInt(1) != 0) {
            emit updateFinished(false, threadId, action,
                data.value("message").toString(QStringLiteral("修改失败")));
            return;
        }
        auto *mgr = UserMgr::GetInstance().get();
        auto group = mgr->GetGroup(threadId);
        if (group) {
            QJsonObject patch;
            patch["thread_id"] = QJsonValue::fromVariant(threadId);
            const QString value = data.value("value").toString();
            if (action == "name")
                patch["name"] = value;
            else if (action == "notice")
                patch["notice"] = value;
            else if (action == "nickname")
                patch["my_nick"] = value;
            mgr->ApplyGroupProfile(patch);
        }
        emit updateFinished(true, threadId, action, QString());
    });

    connect(tcp, &TcpMgr::sig_group_member_op, this, [this](const QJsonObject &data) {
        const qint64 threadId = data.value("thread_id").toVariant().toLongLong();
        const QString action = data.value("action").toString();
        if (data.value("error").toInt(1) != 0) {
            emit memberOpFinished(false, threadId, action,
                data.value("message").toString(QStringLiteral("操作失败")));
            return;
        }
        auto *mgr = UserMgr::GetInstance().get();
        if (data.contains("member_count"))
            mgr->SetGroupMemberCount(threadId, data.value("member_count").toInt());
        //成员名单以服务端为准：邀请、移除、设管理员后统一重拉一次
        if (action == "invite" || action == "remove" || action == "set_admin" ||
            action == "unset_admin" || action == "transfer_owner")
            RequestGroupInfo(threadId);
        emit memberOpFinished(true, threadId, action, data.value("message").toString());
    });

    connect(tcp, &TcpMgr::sig_group_changed, this,
        [this](const QJsonObject &data) { applyGroupChanged(data); });
}

GroupService::~GroupService() = default;

void GroupService::CreateGroup(const QString &name, const QList<int> &members)
{
    //仍有任务在途，本次调用无需重复提交。
    if (_creating)
        return;
    _creating = true;
    const int token = ++_createToken;
    //服务端不回包时不能让按钮一直转：超时后允许重试，回包到达时 token 已过期
    QTimer::singleShot(12000, this, [this, token] {
        if (!_creating || token != _createToken)
            return;
        _creating = false;
        emit createFinished(false, 0, QStringLiteral("建群超时，请重试"));
    });
    QJsonArray list;
    for (int uid : members)
        list.append(uid);
    QJsonObject frame{
        {"fromuid", UserMgr::GetInstance()->GetUid()}, {"name", name}, {"members", list}};
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_CREATE_GROUP_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}

void GroupService::RequestGroupInfo(qint64 thread_id)
{
    if (thread_id <= 0 || _pending_info.contains(thread_id))
        return;
    const qint64 requestId = ++_next_info_request;
    _pending_info.insert(thread_id, {requestId, 0, {}});
    QTimer::singleShot(10000, this, [this, thread_id, requestId] {
        const auto pending = _pending_info.find(thread_id);
        //保存的是最新一轮请求；较早的回包不能覆盖现在的状态。
        if (pending == _pending_info.end() || pending->requestId != requestId)
            return;
        _pending_info.erase(pending);
        emit infoLoaded(false, thread_id, QStringLiteral("群资料加载超时"));
    });
    requestGroupInfoPage(thread_id, 0, requestId);
}

void GroupService::requestGroupInfoPage(qint64 thread_id, int offset, qint64 request_id)
{
    QJsonObject frame{{"fromuid", UserMgr::GetInstance()->GetUid()}, {"thread_id", thread_id},
        {"offset", offset}, {"request_id", request_id}};
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_GET_GROUP_INFO_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}

void GroupService::UpdateGroup(qint64 thread_id, const QString &action, const QString &value)
{
    sendGroupUpdate(thread_id, action, value);
}

void GroupService::sendGroupUpdate(qint64 thread_id, const QString &action, const QString &value,
    qint64 request_id)
{
    if (thread_id <= 0)
        return;
    QJsonObject frame{{"fromuid", UserMgr::GetInstance()->GetUid()}, {"thread_id", thread_id},
        {"action", action}, {"value", value}};
    if (request_id > 0)
        frame["request_id"] = request_id;
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_UPDATE_GROUP_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}

bool GroupService::IsMutePending(qint64 thread_id) const
{
    return _pending_mutes.contains(thread_id);
}

void GroupService::SetMuted(qint64 thread_id, bool muted)
{
    if (thread_id <= 0 || IsMutePending(thread_id))
        return;
    const qint64 requestId = ++_next_mute_request;
    _pending_mutes.insert(thread_id, requestId);
    emit mutePendingChanged();
    QTimer::singleShot(10000, this, [this, thread_id, requestId] {
        if (_pending_mutes.value(thread_id) != requestId)
            return;
        _pending_mutes.remove(thread_id);
        emit mutePendingChanged();
        emit updateFinished(false, thread_id, QStringLiteral("mute"),
            tr("保存消息免打扰超时，请重试。"));
        //服务端可能已保存。重新拉资料，保证读取发生在这次修改之后。
        _pending_info.remove(thread_id);
        RequestGroupInfo(thread_id);
    });
    sendGroupUpdate(thread_id, QStringLiteral("mute"),
        muted ? QStringLiteral("1") : QStringLiteral("0"), requestId);
}

void GroupService::InviteMembers(qint64 thread_id, const QList<int> &members)
{
    if (thread_id <= 0 || members.isEmpty())
        return;
    QJsonArray list;
    for (int uid : members)
        list.append(uid);
    QJsonObject frame{{"fromuid", UserMgr::GetInstance()->GetUid()}, {"thread_id", thread_id},
        {"action", "invite"}, {"members", list}};
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_GROUP_MEMBER_OP_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}

void GroupService::RemoveMember(qint64 thread_id, int target)
{
    QJsonObject frame{{"fromuid", UserMgr::GetInstance()->GetUid()}, {"thread_id", thread_id},
        {"action", "remove"}, {"target", target}};
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_GROUP_MEMBER_OP_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}

void GroupService::SetAdmin(qint64 thread_id, int target, bool admin)
{
    QJsonObject frame{{"fromuid", UserMgr::GetInstance()->GetUid()}, {"thread_id", thread_id},
        {"action", admin ? "set_admin" : "unset_admin"}, {"target", target}};
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_GROUP_MEMBER_OP_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}

void GroupService::LeaveGroup(qint64 thread_id)
{
    QJsonObject frame{{"fromuid", UserMgr::GetInstance()->GetUid()}, {"thread_id", thread_id},
        {"action", "leave"}};
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_GROUP_MEMBER_OP_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}

void GroupService::DismissGroup(qint64 thread_id)
{
    QJsonObject frame{{"fromuid", UserMgr::GetInstance()->GetUid()}, {"thread_id", thread_id},
        {"action", "dismiss"}};
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_GROUP_MEMBER_OP_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}

//5009 的 event 决定处理方式：
//created 新群 / info 改名称公告 / members 人数与角色 / removed 被移出 / dismissed 解散 / message 系统消息
void GroupService::applyGroupChanged(const QJsonObject &data)
{
    const qint64 threadId = data.value("thread_id").toVariant().toLongLong();
    const QString event = data.value("event").toString();
    if (threadId <= 0 || event.isEmpty())
        return;
    auto *mgr = UserMgr::GetInstance().get();

    if (event == "created") {
        const QJsonObject group = data.value("group").toObject();
        QJsonObject thread;
        thread["thread_id"] = QJsonValue::fromVariant(threadId);
        thread["thread_type"] = static_cast<int>(ThreadType::Group);
        thread["group_name"] = group.value("name").toString();
        thread["owner"] = group.value("owner").toInt();
        thread["member_count"] = group.value("member_count").toInt();
        thread["my_role"] = group.value("my_role").toInt();
        thread["time"] = static_cast<double>(QDateTime::currentSecsSinceEpoch());
        mgr->UpsertGroupThread(thread);
        mgr->ApplyGroupProfile(group);
        mgr->SetGroupMembers(threadId, data.value("members").toArray());
        emit groupActivated(threadId);
        return;
    }

    if (event == "info") {
        QJsonObject patch;
        patch["thread_id"] = QJsonValue::fromVariant(threadId);
        if (data.contains("name"))
            patch["name"] = data.value("name").toString();
        if (data.contains("notice"))
            patch["notice"] = data.value("notice").toString();
        if (data.contains("icon")) {
            patch["icon"] = data.value("icon").toString();
            patch["icon_owner"] = data.value("icon_owner").toInt();
        }
        mgr->ApplyGroupProfile(patch);
        //头像变了要立刻去下载，否则线上成员要等下次登录才看到
        if (data.contains("icon")) {
            auto group = mgr->GetGroup(threadId);
            if (group && !group->_icon.isEmpty())
                FileService::GetInstance()->CacheGroupIcon(
                    threadId, group->_icon, group->_icon_owner);
        }
        return;
    }

    if (event == "members") {
        //被邀请的人本地还没有这个群：先建占位再拉资料，避免系统消息没有容器可放
        const bool known = mgr->GetGroup(threadId) != nullptr;
        if (!known) {
            QJsonObject thread;
            thread["thread_id"] = QJsonValue::fromVariant(threadId);
            thread["thread_type"] = static_cast<int>(ThreadType::Group);
            thread["group_name"] = QStringLiteral("群聊");
            mgr->UpsertGroupThread(thread);
        }
        if (data.contains("member_count"))
            mgr->SetGroupMemberCount(threadId, data.value("member_count").toInt());
        //新成员、角色变化、退群都在这条分支；未知群必须补拉，否则群名与成员表一直是空的
        if (!known || data.contains("target"))
            RequestGroupInfo(threadId);
        return;
    }

    //离开与解散都不删本地对象：历史要留着，由 ChatBridge 统一标记状态
    if (event == "removed") {
        emit groupRemoved(threadId, false);
        return;
    }

    if (event == "dismissed") {
        emit groupRemoved(threadId, true);
        return;
    }

    if (event == "message")
        appendSystemMessage(threadId, data.value("message").toObject());
}

//群系统消息：建群、邀请、移除、退群、改名都靠它留痕，居中显示不占气泡
void GroupService::appendSystemMessage(qint64 thread_id, const QJsonObject &message)
{
    auto data = buildSystemMessage(thread_id, message);
    if (!data)
        return;
    ConversationRef conv;
    conv._thread_id = thread_id;
    conv._kind = ThreadType::Group;
    UserMgr::GetInstance()->AppendChatMsgs(conv, {data});
}

void GroupService::TransferOwner(qint64 thread_id, int target)
{
    const QJsonObject frame{{"fromuid", UserMgr::GetInstance()->GetUid()}, {"thread_id", thread_id},
        {"action", "transfer_owner"}, {"target", target}};
    emit TcpMgr::GetInstance()->sig_send_data(
        ReqId::ID_GROUP_MEMBER_OP_REQ, QJsonDocument(frame).toJson(QJsonDocument::Compact));
}
