#include "conversationmodel.h"

#include "core/state/chatdata.h"
#include "core/state/groupdata.h"
#include "core/state/userdata.h"
#include "core/state/usermgr.h"
#include "core/timeformat.h"
#include "protocol/Protocol.h"

#include <algorithm>
#include <memory>
#include <QAbstractListModel>
#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>
#include <QVariant>
#include <QVector>
#include <utility>

//会话行只保留定位键，显示名、最近消息、草稿和未读都从状态层实时取得。

namespace {
//会话预览里的类型占位符，与单聊保持一致
QString typePreview(const std::shared_ptr<TextChatData> &message)
{
    if (!message)
        return {};
    if (message->_recalled)
        return QStringLiteral("撤回了一条消息");
    switch (message->_msg_type) {
    case ChatMsgType::Image:
        return QStringLiteral("[图片]");
    case ChatMsgType::Video:
        return QStringLiteral("[视频]");
    case ChatMsgType::File:
        return message->_file_name.isEmpty() ? QStringLiteral("[文件]")
                                             : QStringLiteral("[文件] ") + message->_file_name;
    case ChatMsgType::System:
        return message->_msg_content;
    case ChatMsgType::MergeRecord:
        return QStringLiteral("[聊天记录]");
    default:
        return message->_msg_content;
    }
}
}

ConversationModel::ConversationModel(QObject *parent) : QAbstractListModel(parent)
{
    auto *mgr = UserMgr::GetInstance().get();
    //好友与群的变化都可能在彼此的通知里发生（登录先写好友再补群），
    //统一在"已变化"之后自己开合 reset，避免嵌套 beginResetModel
    connect(mgr, &UserMgr::FriendListChanged, this, [this] {
        beginResetModel();
        _rows = computeRows();
        endResetModel();
        emit countChanged();
    });
    connect(mgr, &UserMgr::GroupListChanged, this, [this] {
        beginResetModel();
        _rows = computeRows();
        endResetModel();
        emit countChanged();
    });
    //消息变化可能改变排序：先算新顺序，顺序没变才只刷新这一行
    connect(mgr, &UserMgr::ConversationChanged, this, [this](qint64 thread_id, int peer_uid) {
        Row target{peer_uid > 0 ? 1 : 2, peer_uid, thread_id};
        if (target.kind == 1 && target.thread == 0) {
            const int row = indexOfRow(target);
            if (row >= 0)
                target = _rows[row];
        }
        QVector<Row> next = computeRows();
        if (next.size() == _rows.size()) {
            bool same = true;
            for (int i = 0; i < next.size(); ++i) {
                if (next[i].kind != _rows[i].kind || next[i].uid != _rows[i].uid ||
                    next[i].thread != _rows[i].thread) {
                    same = false;
                    break;
                }
            }
            if (same) {
                const int row = indexOfRow(target);
                if (row >= 0) {
                    const auto idx = index(row, 0);
                    const bool visibilityChanged = _rows[row].hidden != next[row].hidden;
                    _rows[row].hidden = next[row].hidden;
                    emit dataChanged(idx, idx, {LastTextRole, LastTimeRole, HiddenRole});
                    if (visibilityChanged)
                        emit countChanged();
                }
                return;
            }
        }
        beginResetModel();
        _rows = std::move(next);
        endResetModel();
        emit countChanged();
    });
    connect(mgr, &UserMgr::GroupInfoChanged, this, [this](qint64 thread_id) {
        const int row = indexOfThreadInternal(thread_id);
        if (row < 0)
            return;
        const auto idx = index(row, 0);
        //成员表更新后，群消息预览里的发送者名字也要重算
        emit dataChanged(idx, idx,
            {DisplayNameRole, InitialRole, MemberCountRole, SubtitleRole, MutedRole, LeftStateRole,
                LastTextRole});
    });
    //刷新会话行和左栏的未读角标。
    connect(mgr, &UserMgr::UnreadChanged, this, [this] {
        if (_rows.isEmpty())
            return;
        emit dataChanged(index(0, 0), index(_rows.size() - 1, 0), {UnreadRole, AtMeRole});
    });
    connect(mgr, &UserMgr::ThreadStateChanged, this, [this](qint64 thread_id) {
        int row = indexOfThread(thread_id);
        if (row < 0)
            return;
        const auto ordered = computeRows();
        //在中查找对应项，查不到时保留末尾位置。
        const auto it = std::find_if(ordered.cbegin(), ordered.cend(),
            [thread_id](const Row &item) { return item.thread == thread_id; });
        if (it != ordered.cend()) {
            const int destination = static_cast<int>(it - ordered.cbegin());
            if (destination != row && beginMoveRows({}, row, row, {},
                                          destination > row ? destination + 1 : destination)) {
                _rows.move(row, destination);
                endMoveRows();
                row = destination;
            }
        }
        const auto idx = index(row, 0);
        emit dataChanged(idx, idx, {DraftRole, MutedRole, PinnedRole});
    });
    connect(mgr, &UserMgr::FriendIconChanged, this, [this](int uid) {
        for (int row = 0; row < _rows.size(); ++row) {
            if (_rows[row].kind == 1 && _rows[row].uid == uid) {
                const auto idx = index(row, 0);
                emit dataChanged(idx, idx, {AvatarRole});
            }
        }
    });
    connect(mgr, &UserMgr::GroupIconChanged, this, [this](qint64 thread_id) {
        for (int row = 0; row < _rows.size(); ++row) {
            if (_rows[row].kind == 2 && _rows[row].thread == thread_id) {
                const auto idx = index(row, 0);
                emit dataChanged(idx, idx, {AvatarRole});
            }
        }
    });
    connect(mgr, &UserMgr::FriendRelationChanged, this, [this](int uid) {
        for (int row = 0; row < _rows.size(); ++row) {
            if (_rows[row].kind == 1 && _rows[row].uid == uid) {
                const auto idx = index(row, 0);
                emit dataChanged(idx, idx, {DisplayNameRole, InitialRole, LastTextRole});
            }
        }
    });
    connect(mgr, &UserMgr::FriendProfileChanged, this, [this](int uid) {
        for (int row = 0; row < _rows.size(); ++row) {
            if (_rows[row].kind == 1 && _rows[row].uid == uid) {
                const auto idx = index(row, 0);
                emit dataChanged(idx, idx, {DisplayNameRole, InitialRole});
            }
        }
    });
    _rows = computeRows(); //登录或刷新后先建一次行视图，避免首屏空白
}

QVector<ConversationModel::Row> ConversationModel::computeRows() const
{
    auto *mgr = UserMgr::GetInstance().get();
    QVector<Row> rows;
    rows.reserve(mgr->PeerCount() + mgr->GroupCount());
    for (int i = 0; i < mgr->PeerCount(); ++i) {
        auto info = mgr->PeerAt(i);
        if (!info)
            continue;
        //先给会话编号一个空值或默认状态，下面根据结果填写。
        const qint64 thread = info->_chat_thread ? info->_chat_thread->_thread_id : 0;
        //还没建立会话的好友只在联系人里出现；打开会话（4001）后才进这张表
        if (thread <= 0)
            continue;
        const auto visibility = info->_chat_thread->_visibility;
        //删除过的会话在同步到未读后可重新出现。隐藏的会话始终进入搜索源。
        if (visibility == ThreadVisibility::Removed && mgr->ThreadUnread(thread) == 0)
            continue;
        Row row;
        row.kind = 1;
        row.uid = info->_uid;
        row.thread = thread;
        row.pinned = info->_chat_thread->_pinned;
        row.hidden = visibility == ThreadVisibility::Hidden;
        rows.push_back(row); //追加到查询结果。
    }
    for (int i = 0; i < mgr->GroupCount(); ++i) {
        auto group = mgr->GroupAt(i);
        if (!group)
            continue;
        const auto visibility = group->_chat_thread ? group->_chat_thread->_visibility
                                                     : ThreadVisibility::Visible;
        if (visibility == ThreadVisibility::Removed && mgr->ThreadUnread(group->_thread_id) == 0)
            continue;
        Row row;
        row.kind = 2;
        row.thread = group->_thread_id;
        row.pinned = group->_chat_thread && group->_chat_thread->_pinned;
        row.hidden = visibility == ThreadVisibility::Hidden;
        rows.push_back(row); //追加到查询结果。
    }
    //置顶优先；同一组里没有消息的会话排在后面，stable_sort 让同时间的行保持原顺序
    const auto activity = [this, mgr](const Row &row) {
        const auto thread = mgr->ThreadData(row.thread);
        return qMax(lastMessageTime(row) * 1000, thread ? thread->_draft_activity : 0);
    };
    //先把条目排成最终展示所需的顺序。
    std::stable_sort(rows.begin(), rows.end(), [&activity](const Row &left, const Row &right) {
        if (left.pinned != right.pinned)
            return left.pinned;
        return activity(left) > activity(right);
    });
    return rows;
}

qint64 ConversationModel::lastMessageTime(const std::shared_ptr<FriendInfo> &info) const
{
    if (!info)
        return 0;
    if (info->_chat_thread) {
        const auto last = info->_chat_thread->LatestMessage();
        if (last && last->_time > 0)
            return last->_time;
    }
    return info->_last_time;
}

qint64 ConversationModel::lastMessageTime(const std::shared_ptr<GroupInfo> &info) const
{
    if (!info)
        return 0;
    if (info->_chat_thread) {
        const auto last = info->_chat_thread->LatestMessage();
        if (last && last->_time > 0)
            return last->_time;
    }
    return info->_last_time;
}

qint64 ConversationModel::lastMessageTime(const Row &row) const
{
    //优先用消息的时间作为排序依据，首次加载历史前使用会话摘要。
    auto *mgr = UserMgr::GetInstance().get();
    if (row.kind == 2)
        return lastMessageTime(mgr->GetGroup(row.thread));
    return lastMessageTime(mgr->GetFriendById(row.uid));
}

QString ConversationModel::lastText(const std::shared_ptr<FriendInfo> &info) const
{
    if (!info)
        return {};
    if (const auto last = info->_chat_thread->LatestMessage())
        return typePreview(last);
    return info->_last_msg;
}

//群聊预览带发送者前缀，和微信一致：不点进去也能看出是谁在说话
QString ConversationModel::lastText(const std::shared_ptr<GroupInfo> &info) const
{
    if (!info)
        return {};
    const auto last = info->_chat_thread->LatestMessage();
    if (!last)
        return {};
    const QString body = typePreview(last);
    if (last->_msg_type == ChatMsgType::System)
        return body;
    auto *mgr = UserMgr::GetInstance().get();
    const QString sender = last->_from_uid == mgr->GetUid()
                               ? QStringLiteral("我")
                               : mgr->GroupSenderName(info->_thread_id, last->_from_uid);
    return sender + QStringLiteral(": ") + body;
}

int ConversationModel::rowCount(const QModelIndex &parent) const
{
    //视图只能访问当前索引表中的顶层会话行。
    if (parent.isValid())
        return 0;
    return _rows.size();
}

int ConversationModel::activeCount() const
{
    return static_cast<int>(std::count_if(
        _rows.cbegin(), _rows.cend(), [](const Row &row) { return !row.hidden; }));
}

QVariant ConversationModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.model() != this || index.column() != 0 || index.row() < 0 ||
        index.row() >= _rows.size())
        return {};
    const Row &row = _rows[index.row()];
    auto *mgr = UserMgr::GetInstance().get();

    if (role == KindRole)
        return row.kind;
    if (role == ThreadIdRole)
        return QVariant::fromValue(row.thread);
    if (role == HiddenRole)
        return row.hidden;

    if (row.kind == 2) {
        auto group = mgr->GetGroup(row.thread);
        if (!group)
            return {};
        switch (role) {
        case UidRole:
            return 0;
        case DisplayNameRole:
            return group->_name;
        case AvatarRole:
            return mgr->GroupIconPath(row.thread);
        case InitialRole:
            return group->_name.isEmpty() ? QStringLiteral("#") : group->_name.left(1).toUpper();
        case LastTextRole:
            return lastText(group);
        case LastTimeRole:
            return TimeFormat::listTime(lastMessageTime(group));
        case UnreadRole:
            return mgr->ThreadUnread(row.thread);
        case MutedRole:
            return group->_muted;
        case AtMeRole:
            return mgr->ThreadAtMe(row.thread);
        case MemberCountRole:
            return group->_member_count;
        case FriendRole:
            return false;
        case LeftStateRole:
            return group->_left_state;
        case PinnedRole:
            return group->_chat_thread && group->_chat_thread->_pinned;
        case DraftRole:
            return group->_chat_thread ? group->_chat_thread->_draft_preview : QString();
        case SubtitleRole:
            //离开的群用状态文字替换人数：列表上一眼能看出这个群已经不能发言
            if (group->_left_state == 1)
                return QStringLiteral("已被移出群聊");
            if (group->_left_state == 2)
                return QStringLiteral("群聊已解散");
            if (group->_left_state == 3)
                return QStringLiteral("已不在该群");
            return group->_member_count > 0 ? QStringLiteral("%1 人").arg(group->_member_count)
                                            : QString();
        default:
            return {};
        }
    }

    auto info = mgr->GetFriendById(row.uid);
    if (!info)
        return {};
    switch (role) {
    case UidRole:
        return info->_uid;
    case DisplayNameRole:
        return DisplayName(info->_back, info->_nick, info->_name);
    case AvatarRole:
        return info->_icon;
    case InitialRole: {
        const QString name = DisplayName(info->_back, info->_nick, info->_name);
        return name.isEmpty() ? QStringLiteral("#") : name.left(1).toUpper();
    }
    case LastTextRole:
        return lastText(info);
    case LastTimeRole:
        return TimeFormat::listTime(lastMessageTime(info));
    case UnreadRole:
        return mgr->ThreadUnread(row.thread);
    case MutedRole:
        return info->_chat_thread->_muted;
    case AtMeRole:
        return false;
    case MemberCountRole:
        return 0;
    case FriendRole:
        return info->_is_friend;
    case LeftStateRole:
        return 0;
    case PinnedRole:
        return info->_chat_thread->_pinned;
    case DraftRole:
        return info->_chat_thread->_draft_preview;
    case SubtitleRole:
        return QString();
    default:
        return {};
    }
}

QHash<int, QByteArray> ConversationModel::roleNames() const
{
    //这里定义 QML 委托可以读取的字段名称。
    return {
        {KindRole, "kind"},
        {ThreadIdRole, "threadId"},
        {UidRole, "uid"},
        {DisplayNameRole, "displayName"},
        {AvatarRole, "icon"},
        {InitialRole, "initial"},
        {LastTextRole, "lastText"},
        {LastTimeRole, "lastTime"},
        {UnreadRole, "unread"},
        {MutedRole, "muted"},
        {AtMeRole, "atMe"},
        {MemberCountRole, "memberCount"},
        {FriendRole, "isFriend"},
        {LeftStateRole, "leftState"},
        {SubtitleRole, "subtitle"},
        {PinnedRole, "pinned"},
        {DraftRole, "draft"},
        {HiddenRole, "hidden"},
    };
}

int ConversationModel::indexOfRow(const Row &row) const
{
    //准备i，下面的处理使用这个值。
    for (int i = 0; i < _rows.size(); ++i) {
        if (_rows[i].kind != row.kind)
            continue;
        if (row.kind == 2 && _rows[i].thread == row.thread)
            return i;
        if (row.kind == 1 && _rows[i].uid == row.uid)
            return i;
    }
    return -1;
}

int ConversationModel::indexOfThreadInternal(qint64 thread_id) const
{
    //在会话行索引中比较会话 ID，不依赖显示名。
    for (int i = 0; i < _rows.size(); ++i) {
        if (_rows[i].kind == 2 && _rows[i].thread == thread_id)
            return i;
    }
    return -1;
}

int ConversationModel::indexOfThread(qint64 thread_id) const
{
    const int row = indexOfThreadInternal(thread_id);
    if (row >= 0)
        return row;
    for (int i = 0; i < _rows.size(); ++i) {
        if (_rows[i].thread == thread_id)
            return i;
    }
    return -1;
}

void ConversationModel::refreshRow(int row)
{
    if (row < 0 || row >= _rows.size())
        return;
    const auto idx = index(row, 0);
    emit dataChanged(idx, idx);
}

QVariantMap ConversationModel::get(int row) const
{
    const QModelIndex idx = index(row, 0);
    QVariantMap map;
    //roleNames() 每次返回一个新容器，必须取一份再遍历，不能同时用两个临时对象
    const auto roles = roleNames();
    for (auto it = roles.cbegin(); it != roles.cend(); ++it)
        map.insert(QString::fromUtf8(it.value()), data(idx, it.key()));
    return map;
}
