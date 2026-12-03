#include "chatdata.h"
#include "core/store/localstore.h"
#include "protocol/Protocol.h"
#include "userdata.h"
#include "usermgr.h"

#include <algorithm>
#include <memory>
#include <mutex>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <utility>
#include <vector>

//好友索引和显示顺序指向同一份对象。收到新快照时原地刷新资料，保留已经打开的会话和消息。

namespace {
StoredFriend storedFromFriend(const FriendInfo &info, qint64 added_at)
{
    StoredFriend stored;
    stored.uid = info._uid;
    stored.name = info._name;
    stored.nick = info._nick;
    stored.remark = info._back;
    stored.icon = info._icon;
    stored.sex = info._sex;
    stored.signature = info._desc;
    stored.is_friend = info._is_friend;
    stored.added_at = added_at;
    stored.tags = info._tags;
    return stored;
}
}

//好友备注与标签改成功: 只改自己这一侧的显示名与分组, 对方的昵称与别人给他的备注都不变
bool UserMgr::UpdateFriendRelation(int uid, const QString &remark, const QStringList &tags)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto find_it = _friend_map.find(uid);
    if (find_it == _friend_map.end() || !(*find_it))
        return false;
    (*find_it)->_back = remark;
    (*find_it)->_tags = tags;
    LocalStore::GetInstance()->SaveFriend(storedFromFriend(**find_it, 0));
    LocalStore::GetInstance()->SaveFriendTags(uid, tags);
    emit FriendRelationChanged(uid);
    emit FriendTagsChanged(); //标签集合可能新增或消失，筛选条要重算
    return true;
}

void UserMgr::MarkFriendAccountClosed(int uid)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    const auto info = _friend_map.value(uid);
    if (!info || (info->isAccountClosed() && !info->_is_friend && info->_icon.isEmpty()))
        return;

    emit FriendListAboutToChange();
    info->_name = QString::fromStdString(ClosedAccountName(uid));
    info->_nick = tr("已注销用户");
    info->_is_friend = false;
    info->_icon.clear();
    info->_desc.clear();
    info->_sex = 0; //设置资料中的性别值。
    //移除好友索引。
    _friend_list.erase(
        std::remove(_friend_list.begin(), _friend_list.end(), info), _friend_list.end());
    LocalStore::GetInstance()->SaveFriend(storedFromFriend(*info, 0));
    emit FriendListChanged(); //通知联系人列表刷新索引。
    emit FriendTagsChanged();
    emit FriendProfileChanged(uid);
    emit FriendIconChanged(uid);
}

//好友文字资料变了：昵称、签名、性别按推送值覆盖。
//头像不在这里更新：_icon 可能是已经下载好的本地路径，改由 FileService 下载完成后统一替换，
//避免推送到达时头像先变成文件名、等下载完才恢复
bool UserMgr::UpdateFriendProfile(int uid, const QString &nick, const QString &desc, int sex)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto find_it = _friend_map.find(uid);
    if (find_it == _friend_map.end() || !(*find_it) || (*find_it)->isAccountClosed())
        return false;

    bool changed = false;
    if ((*find_it)->_nick != nick) {
        (*find_it)->_nick = nick;
        changed = true;
    }
    if ((*find_it)->_desc != desc) {
        (*find_it)->_desc = desc;
        changed = true;
    }
    if (sex >= 0 && (*find_it)->_sex != sex) {
        (*find_it)->_sex = sex;
        changed = true;
    }

    if (changed) {
        LocalStore::GetInstance()->SaveFriend(storedFromFriend(**find_it, 0));
        emit FriendProfileChanged(uid);
    }
    return changed;
}

//删好友失败时把人放回联系人列表：对象一直在 _friend_map 里，恢复只是重新挂回列表
void UserMgr::RestoreFriend(int uid)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto find_it = _friend_map.find(uid);
    if (find_it == _friend_map.end() || !(*find_it) || (*find_it)->_is_friend ||
        (*find_it)->isAccountClosed())
        return;

    //在好友索引中检查是否有一项符合条件。
    const bool listed = std::any_of(_friend_list.begin(), _friend_list.end(),
        [uid](const auto &info) { return info && info->_uid == uid; });
    if (listed)
        return;

    emit FriendListAboutToChange();
    (*find_it)->_is_friend = true;
    _friend_list.push_back(*find_it); //追加到好友索引。
    LocalStore::GetInstance()->SetFriendActive(uid, true);
    emit FriendListChanged(); //通知联系人列表刷新索引。
    emit FriendTagsChanged();
}

//所有好友标签去重后按名称排序，空标签不会出现在筛选条里
QStringList UserMgr::AllTags() const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    QStringList all;
    for (const auto &info : _friend_list) {
        if (!info)
            continue;
        for (const auto &tag : info->_tags) {
            if (!tag.isEmpty() && !all.contains(tag))
                all.append(tag);
        }
    }
    all.sort();
    return all;
}

void UserMgr::SetContactIcon(int uid, const QString &icon)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    bool friend_changed = false; //好友列表是否有变化
    bool apply_changed = false; //申请列表是否有变化

    auto iter = _friend_map.find(uid);
    if (iter != _friend_map.end() && !iter.value()->isAccountClosed() &&
        iter.value()->_icon != icon) {
        iter.value()->_icon = icon; //好友行换成缓存路径
        friend_changed = true;
    }

    for (auto &apply : _apply_list) {
        //同一 uid 可能有收到/发出两条申请，全部一起刷新
        if (apply->_uid == uid && apply->_icon != icon) {
            apply->_icon = icon; //申请行也换，否则只有好友列表变
            apply_changed = true;
        }
    }

    if (friend_changed)
        emit FriendIconChanged(uid); //只刷新好友列表对应行
    if (apply_changed)
        emit ApplyIconChanged(uid); //只刷新申请列表对应行
}

void UserMgr::AppendApplyList(QJsonArray array)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    emit ApplyListAboutToChange();
    for (const QJsonValue &value : array) {
        auto name = value["name"].toString();
        auto desc = value["desc"].toString();
        auto icon = value["icon"].toString();
        auto nick = value["nick"].toString();
        auto sex = value["sex"].toInt(); //取出本次处理用的资料中的性别值。
        auto uid = value["uid"].toInt();
        auto status = value["status"].toInt();
        auto direction = value["direction"].toInt();
        auto id = value["id"].toVariant().toLongLong();
        auto apply =
            std::make_shared<ApplyInfo>(uid, name, desc, icon, nick, sex, status, direction, id);
        //重连会重新下发完整申请列表：同一个人同一方向只保留一条，
        //否则断线一次，待处理申请就会翻一倍
        auto existing = std::find_if(
            _apply_list.begin(), _apply_list.end(), [uid, direction](const auto &item) {
                return item && item->_uid == uid && item->_direction == direction;
            });
        if (existing != _apply_list.end())
            *existing = std::move(apply);
        else
            _apply_list.push_back(std::move(apply)); //追加到好友申请列表。
    }
    //新的申请排在上面：登录首屏也按 id 倒序，和收到通知时的插入方向一致
    std::stable_sort(_apply_list.begin(), _apply_list.end(),
        [](const auto &left, const auto &right) { return left->_id > right->_id; });
    _apply_seq = 0;
    for (const auto &apply : _apply_list)
        if (apply)
            _apply_seq = qMax(_apply_seq, apply->_id);

    emit ApplyListChanged(); //通知界面重新读取申请列表。
}

void UserMgr::AppendFriendList(QJsonArray array)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    emit FriendListAboutToChange();
    QSet<int> incoming;
    QSet<int> listed;
    for (const auto &info : _friend_list)
        if (info)
            listed.insert(info->_uid);
    QVector<StoredFriend> stored;
    qint64 order = 0;
    for (const QJsonValue &value : array) {
        auto name = value["name"].toString();
        auto desc = value["desc"].toString();
        auto icon = value["icon"].toString();
        auto nick = value["nick"].toString();
        auto sex = value["sex"].toInt(); //取出本次处理用的资料中的性别值。
        auto uid = value["uid"].toInt();
        auto back = value["back"].toString();
        if (uid <= 0 || incoming.contains(uid))
            continue;
        QStringList tags; //标签随好友列表下发；缺字段时是空数组，不影响旧数据
        for (const auto &tag : value["tags"].toArray()) {
            const QString text = tag.toString();
            if (!text.isEmpty() && !tags.contains(text))
                tags.append(text); //追加到联系人标签。
        }

        //本地缓存里已经有这个人时原地更新：登录前恢复过一份，直接 push 会出现两行
        auto info = _friend_map.value(uid);
        if (info && info->isAccountClosed())
            continue;
        incoming.insert(uid);
        if (!info) {
            info = std::make_shared<FriendInfo>(uid, name, nick, icon, sex, desc, back);
            _friend_map.insert(uid, info); //登记到好友索引。
        } else {
            info->_name = name;
            info->_nick = nick;
            info->_icon = icon;
            info->_sex = sex;
            info->_desc = desc;
            info->_back = back;
            info->_is_friend = true;
        }
        if (!listed.contains(uid))
            _friend_list.push_back(info); //追加到好友索引。
        info->_tags = tags;
        stored.push_back(storedFromFriend(*info, ++order));
    }

    //服务端的好友表是完整快照：本地有、这次没下发的说明关系已经不在（对方删了我，
    //或我在别处删了）。只把联系人项摘掉，对象与历史会话继续保留。
    for (const auto &info : _friend_list) {
        if (!info || !info->_is_friend || incoming.contains(info->_uid))
            continue;
        info->_is_friend = false;
        stored.push_back(storedFromFriend(*info, ++order));
    }
    //移除好友索引。
    _friend_list.erase(std::remove_if(_friend_list.begin(), _friend_list.end(),
                           [](const auto &info) { return info && !info->_is_friend; }),
        _friend_list.end());

    LocalStore::GetInstance()->SaveFriends(stored);
    emit FriendListChanged(); //通知联系人列表刷新索引。
    emit FriendTagsChanged(); //整表重建后筛选条按新的标签并集刷新
}

bool UserMgr::AlreadySentApply(int uid)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    for (auto &apply : _apply_list) {
        if (apply->_uid == uid && apply->_direction == 1 && apply->_status == 0)
            return true;
    }
    return false;
}

//收到新申请：同一个人只保留一条，更新后挪到最前面（列表按新旧从上往下）
void UserMgr::AddApplyList(std::shared_ptr<ApplyInfo> app)
{
    if (!app)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    emit ApplyListAboutToChange();
    app->_id = ++_apply_seq;
    //在好友申请列表中查找对应项，查不到时保留末尾位置。
    auto existing = std::find_if(_apply_list.begin(), _apply_list.end(), [&app](const auto &item) {
        return item && item->_uid == app->_uid && item->_direction == app->_direction;
    });
    if (existing != _apply_list.end())
        _apply_list.erase(existing); //移除好友申请列表。
    _apply_list.insert(_apply_list.begin(), std::move(app)); //登记到好友申请列表。
    emit ApplyListChanged(); //通知界面重新读取申请列表。
}

//我发出的申请：同一个人只保留一条，重复申请时更新留言与状态
void UserMgr::AddSentApply(
    int uid, const QString &name, const QString &nick, const QString &icon, const QString &desc)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    for (auto it = _apply_list.begin(); it != _apply_list.end(); ++it) {
        //先校验这条记录属于目标账号，再修改持久化状态。
        if (!(*it) || (*it)->_uid != uid || (*it)->_direction != 1)
            continue;
        emit ApplyListAboutToChange();
        auto apply = *it;
        apply->_name = name;
        apply->_nick = nick;
        apply->_icon = icon;
        apply->_desc = desc;
        apply->_status = 0; //设置状态码。
        apply->_id = ++_apply_seq;
        _apply_list.erase(it); //移除好友申请列表。
        _apply_list.insert(_apply_list.begin(), apply); //刚发出的申请排最上面
        emit ApplyListChanged(); //通知界面重新读取申请列表。
        return;
    }

    emit ApplyListAboutToChange();
    //登记到好友申请列表。
    _apply_list.insert(_apply_list.begin(),
        std::make_shared<ApplyInfo>(uid, name, desc, icon, nick, 0, 0, 1, ++_apply_seq));
    emit ApplyListChanged(); //通知界面重新读取申请列表。
}

void UserMgr::SetApplyStatus(int uid, int status, int direction)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    for (auto &apply : _apply_list) {
        //先校验这条记录属于目标账号，再修改持久化状态。
        if (apply->_uid != uid || apply->_direction != direction || apply->_status == status)
            continue;
        emit ApplyListAboutToChange();
        apply->_status = status;
        emit ApplyListChanged(); //通知界面重新读取申请列表。
        return;
    }
}

//对方目前是否仍是好友：删好友后对象仍留在 _friend_map 里承载会话，
//所以必须看 _is_friend，否则搜索时会把已删的人当成好友，导致无法重新申请
bool UserMgr::CheckFriendById(int uid)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto it = _friend_map.constFind(uid);
    return it != _friend_map.constEnd() && *it && (*it)->_is_friend;
}

//把已有对象恢复成好友：删过好友后对象还留在 _friend_map 里（会话与历史要保留），
//重新通过验证时不能直接 return，否则联系人列表永远少这个人
static void restoreFriendEntry(
    std::vector<std::shared_ptr<FriendInfo>> &list, const std::shared_ptr<FriendInfo> &info)
{
    if (!info)
        return;
    info->_is_friend = true;
    //在中检查是否有一项符合条件。
    const bool listed = std::any_of(list.begin(), list.end(),
        [&info](const auto &item) { return item && item->_uid == info->_uid; });
    if (!listed)
        list.push_back(info);
}

void UserMgr::AddFriend(std::shared_ptr<AuthRsp> auth_rsp)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto existing = _friend_map.value(auth_rsp->_uid);
    if (existing) {
        if (existing->isAccountClosed())
            return;
        emit FriendListAboutToChange();
        existing->_name = auth_rsp->_name;
        existing->_nick = auth_rsp->_nick;
        existing->_icon = auth_rsp->_icon;
        existing->_sex = auth_rsp->_sex;
        existing->_back = auth_rsp->_back;
        if (!auth_rsp->_tags.isEmpty())
            existing->_tags = auth_rsp->_tags;
        restoreFriendEntry(_friend_list, existing);
        LocalStore::GetInstance()->SaveFriend(storedFromFriend(*existing, 0));
        if (!auth_rsp->_tags.isEmpty())
            LocalStore::GetInstance()->SaveFriendTags(existing->_uid, existing->_tags);
        emit FriendListChanged(); //通知联系人列表刷新索引。
        emit FriendTagsChanged();
        return;
    }
    auto friend_info = std::make_shared<FriendInfo>(auth_rsp);
    emit FriendListAboutToChange();
    _friend_map[friend_info->_uid] = friend_info;
    _friend_list.push_back(friend_info); //列表与索引必须同时维护，否则新好友不会出现在列表里
    LocalStore::GetInstance()->SaveFriend(
        storedFromFriend(*friend_info, QDateTime::currentSecsSinceEpoch()));
    emit FriendListChanged(); //通知联系人列表刷新索引。
}

void UserMgr::AddFriend(std::shared_ptr<AuthInfo> auth_info)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto existing = _friend_map.value(auth_info->_uid);
    if (existing) {
        if (existing->isAccountClosed())
            return;
        emit FriendListAboutToChange();
        existing->_name = auth_info->_name;
        existing->_nick = auth_info->_nick;
        existing->_icon = auth_info->_icon;
        existing->_sex = auth_info->_sex;
        existing->_back = auth_info->_back;
        if (!auth_info->_tags.isEmpty())
            existing->_tags = auth_info->_tags;
        restoreFriendEntry(_friend_list, existing);
        LocalStore::GetInstance()->SaveFriend(storedFromFriend(*existing, 0));
        if (!auth_info->_tags.isEmpty())
            LocalStore::GetInstance()->SaveFriendTags(existing->_uid, existing->_tags);
        emit FriendListChanged(); //通知联系人列表刷新索引。
        emit FriendTagsChanged();
        return;
    }
    auto friend_info = std::make_shared<FriendInfo>(auth_info);
    emit FriendListAboutToChange();
    _friend_map[friend_info->_uid] = friend_info;
    _friend_list.push_back(friend_info); //追加到好友索引。
    LocalStore::GetInstance()->SaveFriend(
        storedFromFriend(*friend_info, QDateTime::currentSecsSinceEpoch()));
    emit FriendListChanged(); //通知联系人列表刷新索引。
}

//登录返回的会话列表是分页的，这里只负责把本页的会话合并进来。
//不能像旧实现那样先把所有好友的 thread_id 清零：第二页之后的会话会短暂失去映射，
//本地缓存恢复出来的映射也会被一起抹掉，表现为"重启后有些会话点不开"
void UserMgr::SetChatThreads(const QJsonArray &threads)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    AppendChatThreads(threads);
    emit FriendListChanged(); //通知联系人列表刷新索引。
}

//会话列表同时含单聊与群聊：按 thread_type 分流，未读与最后活动时间都按 thread 记
void UserMgr::AppendChatThreads(const QJsonArray &threads)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    const auto fillPreview = [this](const QJsonObject &item,
                                 const std::shared_ptr<ChatThreadData> &thread) {
        const auto preview = item.value("preview").toObject();
        if (!thread || thread->_thread_id == _window_thread || !thread->_chat_msgs.empty() ||
            preview.isEmpty())
            return;
        auto message = std::make_shared<TextChatData>(QString{}, preview.value("text").toString(),
            preview.value("sender").toInt(), item.value("uid").toInt(), 0, thread->_thread_id,
            ChatMessageStatus::Sent);
        //取出本次处理用的消息类型。
        message->_msg_type = static_cast<ChatMsgType>(preview.value("type").toInt());
        message->_time = item.value("time").toInteger();
        message->_recalled = preview.value("recalled").toBool(); //取出本次处理用的撤回标记。
        thread->_chat_msgs.push_back(std::move(message));
    };
    for (const auto &value : threads) {
        const QJsonObject item = value.toObject();
        const qint64 thread_id = item.value("thread_id").toVariant().toLongLong();
        if (thread_id <= 0)
            continue;
        if (item.value("thread_type").toInt(1) == static_cast<int>(ThreadType::Group)) {
            UpsertGroupThread(item);
            fillPreview(item, findThreadData(thread_id));
            continue;
        }

        const int uid = item.value("uid").toInt();
        if (uid <= 0)
            continue;
        auto info = GetFriendById(uid);
        if (!info) {
            //会话先于联系人列表到达时也用服务端给出的关系。
            info = std::make_shared<FriendInfo>(uid, item.value("name").toString(),
                item.value("nick").toString(), item.value("icon").toString(),
                item.value("sex").toInt(), QString(), QString());
            info->_is_friend = item.value("is_friend").toBool();
            _friend_map[uid] = info;
            //落一条最小资料：否则重启后这个会话没有对象可挂，历史也读不回来
            LocalStore::GetInstance()->SaveFriend(storedFromFriend(*info, 0));
        } else if (item.contains("is_friend") && !info->isAccountClosed() &&
                   info->_is_friend != item.value("is_friend").toBool()) {
            info->_is_friend = item.value("is_friend").toBool();
            LocalStore::GetInstance()->SaveFriend(storedFromFriend(*info, 0));
            emit FriendRelationChanged(uid);
        }
        info->_chat_thread->_thread_id = thread_id;
        auto &latest = info->_chat_thread->_latest_snapshot_id;
        latest = qMax(latest, item.value("message_id").toInteger());
        if (item.value("name").toString() == QString::fromStdString(ClosedAccountName(uid)))
            MarkFriendAccountClosed(uid);
        //会话最后活动时间只用于首屏排序，拉回历史后会被真实消息时间覆盖
        info->_last_time = item.value("time").toVariant().toLongLong();
        //未读以服务端为准：登录时恢复，之后由本地收到消息与打开会话增减
        info->_chat_thread->_first_unread_id = item.value("first_unread_id").toInteger();
        const int unread = item.value("unread").toInt(0);
        if (unread > 0)
            _unread[thread_id] = unread;
        else
            _unread.remove(thread_id); //按键移除未读计数。

        auto store = LocalStore::GetInstance();
        store->EnsureThread(thread_id, static_cast<int>(ThreadType::Private), uid);
        store->SaveThreadTime(thread_id, info->_last_time);
        store->SaveThreadUnread(thread_id, unread, _at_me_threads.contains(thread_id));
        MarkMessagesReadTo(thread_id, item.value("peer_read_message_id").toInteger());
        fillPreview(item, info->_chat_thread);
    }
    emit UnreadChanged();
}

void UserMgr::RefreshFriendList()
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    emit FriendListAboutToChange();
    emit FriendListChanged(); //通知联系人列表刷新索引。
}

int UserMgr::FriendCount() const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return static_cast<int>(_friend_list.size());
}

std::shared_ptr<FriendInfo> UserMgr::FriendAt(int index) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (index < 0 || index >= static_cast<int>(_friend_list.size()))
        return nullptr;
    return _friend_list[index];
}

//会话对象包含已删好友但仍有历史的人：会话列表不能因为关系没了就把记录藏起来
int UserMgr::PeerCount() const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _friend_map.size();
}

std::shared_ptr<FriendInfo> UserMgr::PeerAt(int index) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (index < 0 || index >= _friend_map.size())
        return nullptr;
    auto it = _friend_map.cbegin();
    std::advance(it, index);
    return it.value();
}

//删好友只动联系人列表：对象留在 _friend_map 里，会话与历史继续可用
void UserMgr::RemoveFriend(int uid)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto find_it = _friend_map.find(uid);
    if (find_it == _friend_map.end() || !(*find_it))
        return;

    emit FriendListAboutToChange();
    (*find_it)->_is_friend = false;
    //移除好友索引。
    _friend_list.erase(std::remove_if(_friend_list.begin(), _friend_list.end(),
                           [uid](const auto &info) { return !info || info->_uid == uid; }),
        _friend_list.end());
    //只置标志、不删行：历史会话与库里已经同步下来的消息都还要用这个 uid 渲染
    LocalStore::GetInstance()->SetFriendActive(uid, false);
    emit FriendListChanged(); //通知联系人列表刷新索引。
    emit FriendTagsChanged(); //标签筛选条要按新的好友集合重算
}

std::shared_ptr<FriendInfo> UserMgr::GetFriendById(int uid)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto find_it = _friend_map.find(uid);
    if (find_it == _friend_map.end()) {
        return nullptr;
    }

    return *find_it;
}

int UserMgr::ApplyCount() const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return static_cast<int>(_apply_list.size());
}

std::shared_ptr<ApplyInfo> UserMgr::ApplyAt(int index) const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (index < 0 || index >= static_cast<int>(_apply_list.size()))
        return nullptr;
    return _apply_list[index];
}
