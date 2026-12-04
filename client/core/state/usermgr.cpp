#include "usermgr.h"

#include "chatdata.h"
#include "core/store/localstore.h"
#include "groupdata.h"
#include "protocol/Protocol.h"
#include "userdata.h"

#include <memory>
#include <mutex>
#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonDocument>
#include <QObject>
#include <QStandardPaths>
#include <QString>
#include <QTextDocument>
#include <QVariant>
#include <utility>

//这里只负责账号级的共享状态，以及缓存恢复和账号切换。不同业务的读写在各自实现文件中。

namespace {
constexpr qint64 MaxAvatarBytes = 4 * 1024 * 1024;

//头像文件按 PNG 签名和 IEND 尾块校验：下载中断留下的半截文件不能当图片用
bool isAvatarPng(const QByteArray &png)
{
    //先核对 PNG 文件头和长度，下载中途留下的文件不能当成有效头像。
    static const QByteArray signature("\x89PNG\r\n\x1a\n", 8);
    if (png.size() <= signature.size() + 8 || png.size() > MaxAvatarBytes ||
        !png.startsWith(signature))
        return false;
    return png.mid(png.size() - 8, 4) == QByteArrayLiteral("IEND");
}

//直接给 data URL：同一路径覆盖保存后 Image 会命中旧缓存，data URL 每次都是新内容
QString avatarSource(const QByteArray &png)
{
    //将头像字节编成 QML 能直接显示的 data URL，替换文件后不会命中相同 URL 的缓存。
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(png.toBase64());
}

//草稿是带格式的 HTML，会话列表只显示一行纯文本。空段落与换行都压成空格，
//并截断到 120 字，避免一条很长的草稿把整行布局撑坏。
//空文档的 toHtml() 也会返回完整 HTML 骨架，不能只看"html 非空"就当成草稿
QVariantMap decodeDraft(const QString &stored)
{
    if (stored.isEmpty())
        return {};
    if (stored.startsWith(QLatin1Char('{'))) {
        const auto document = QJsonDocument::fromJson(stored.toUtf8());
        if (document.isObject())
            return document.object().toVariantMap();
    }
    return {{QStringLiteral("html"), stored}};
}

QString draftPreview(const QVariantMap &draft)
{
    const QString html = draft.value("html").toString();
    QTextDocument doc;
    doc.setHtml(html); //从富文本恢复可显示的文档。
    const QString raw = doc.toPlainText();
    //图片/表情在文本里是对象替换符；只有它们没有文字时，仍算一条草稿
    const bool has_object = raw.contains(QChar::ObjectReplacementCharacter);
    QString text = raw;
    text.remove(QChar::ObjectReplacementCharacter); //按键移除消息正文。
    text.replace(QChar::ParagraphSeparator, QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text = text.simplified();
    if (!text.isEmpty())
        return text.left(120);
    if (has_object)
        return html.contains(QStringLiteral("qrc:/res/emoji/")) ? QStringLiteral("[表情]")
                                                                : QStringLiteral("[图片]");
    const auto attachments = draft.value("attachments").toList();
    if (attachments.isEmpty())
        return {};
    const QString name = attachments.first().toMap().value("name").toString();
    return attachments.size() == 1
               ? name
               : QObject::tr("%1 等 %2 个附件").arg(name).arg(attachments.size());
}
}

UserMgr::UserMgr() : _user_info(nullptr)
{
}

UserMgr::~UserMgr()
{
}

//登录后先恢复本机头像；服务端 icon 仍保留，换设备时作为兜底
void UserMgr::SetUserInfo(std::shared_ptr<UserInfo> user_info)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    const QString previousIcon = GetIcon();
    const bool accountChanged = !_user_info || _user_info->_uid != user_info->_uid;
    _user_info = std::move(user_info);
    _localIcon.clear();
    if (accountChanged)
        CleanPendingImages();
    const QString path = LocalAvatarPath();
    if (!path.isEmpty()) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly) && file.size() <= MaxAvatarBytes) {
            const QByteArray png = file.read(MaxAvatarBytes + 1);
            if (isAvatarPng(png))
                _localIcon = avatarSource(png);
        }
    }
    if (GetIcon() != previousIcon)
        emit UserIconChanged();
}

std::shared_ptr<UserInfo> UserMgr::GetUserInfo()
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _user_info;
}

//本人资料改成功: 更新本地缓存并通知界面; 昵称与签名允许清空, 性别 0 表示不公开
void UserMgr::UpdateMyProfile(const QString &nick, int sex, const QString &desc)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (!_user_info)
        return;
    _user_info->_nick = nick;
    _user_info->_sex = sex;
    _user_info->_desc = desc;
    emit UserProfileChanged();
}

int UserMgr::GetUid()
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _user_info ? _user_info->_uid : 0;
}

void UserMgr::SetToken(const QString &token)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    _token = token; //资源服务器复用聊天登录下发的token
}

QString UserMgr::GetToken() const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    return _token;
}

//账号数据根目录：users/<uid>/
//头像、好友头像缓存、聊天图片和临时上传图都放在这里，本地登录多个账号也不会互相串
QString UserMgr::AccountRootPath()
{
    auto mgr = GetInstance();
    std::lock_guard<std::recursive_mutex> lock(mgr->_mtx);
    const int uid = mgr->_user_info ? mgr->_user_info->_uid : 0;
    if (uid <= 0)
        return {};

    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (root.isEmpty())
        return {};

    //按当前平台的路径规则生成本机文件位置。
    return QDir(root).filePath(QStringLiteral("users/%1").arg(uid));
}

QString UserMgr::LocalAvatarPath()
{
    const QString account = AccountRootPath();
    if (account.isEmpty())
        return {};
    return QDir(account).filePath(QStringLiteral("avatar.png")); //按当前平台的路径规则生成本机文件位置。
}

//下载中断、进程被杀都会留下半截文件；只校验非空会把残图当成已缓存，之后不再重试
bool UserMgr::IsCompleteAvatarFile(const QString &path)
{
    if (path.isEmpty())
        return false;

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    if (file.size() <= 16 || file.size() > MaxAvatarBytes)
        return false;

    static const QByteArray signature("\x89PNG\r\n\x1a\n", 8);
    if (file.read(8) != signature)
        return false;

    //IEND是PNG最后一个块，文件被截断时读不到；只认最后8字节里的块类型
    if (!file.seek(file.size() - 8))
        return false;
    return file.read(4) == QByteArrayLiteral("IEND");
}

QString UserMgr::GetIcon() const
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (!_user_info)
        return {}; //还没登录
    return _localIcon.isEmpty() ? _user_info->_icon : _localIcon; //本机优先，缺失回落服务端
}

//只更新内存中的显示头像；写盘由裁剪器完成，失败时不发布变更
bool UserMgr::SetLocalAvatar(const QByteArray &png)
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    if (GetUid() <= 0 || !isAvatarPng(png))
        return false;

    const QString source = avatarSource(png);
    if (_localIcon != source) {
        _localIcon = source;
        emit UserIconChanged();
    }
    return true;
}

//把本地库装回内存：好友、群、成员、会话映射与每条会话的预览。
//这一步在 2002 之前执行，网络回来之前列表就已经有内容，不必等服务端逐个下发
void UserMgr::RestoreFromCache()
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto store = LocalStore::GetInstance();
    if (!store->IsOpen())
        return;

    const auto friends = store->LoadFriends();
    for (const auto &item : friends) {
        auto info = std::make_shared<FriendInfo>(
            item.uid, item.name, item.nick, item.icon, item.sex, item.signature, item.remark);
        info->_tags = item.tags;
        info->_is_friend = item.is_friend;
        info->_chat_thread->_thread_id = 0; //重置会话标识。
        _friend_map.insert(item.uid, info); //登记到好友索引。
        if (item.is_friend)
            _friend_list.push_back(info); //追加到好友索引。
    }

    const auto groups = store->LoadGroups();
    for (const auto &item : groups) {
        auto group = std::make_shared<GroupInfo>(item.thread_id);
        group->_name = item.name;
        group->_notice = item.notice;
        group->_owner_id = item.owner_id;
        group->_my_role = item.my_role;
        group->_my_nick = item.my_nick;
        group->_muted = item.muted;
        group->_left_state = item.left_state;
        group->_member_count = item.member_count;
        group->_created_at = item.created_at;
        _group_map.insert(item.thread_id, group); //登记到群聊索引。
        _group_list.push_back(group); //追加到群聊索引。
    }

    //成员整表读回：气泡上的发送者名字、@ 候选与群昵称都靠它，不必等 5004
    for (const auto &item : store->LoadMembers()) {
        auto group = _group_map.value(item.thread_id);
        if (!group)
            continue;
        group->_member_map.insert(
            item.uid, GroupMember(item.uid, item.name, item.nick, item.icon, item.sex, item.role,
                          item.group_nick, item.joined_at));
    }

    const auto threads = store->LoadThreads();
    for (const auto &item : threads) {
        std::shared_ptr<ChatThreadData> data;
        if (item.thread_type == static_cast<int>(ThreadType::Group)) {
            auto group = _group_map.value(item.thread_id);
            if (!group)
                continue;
            group->_last_time = item.last_time;
            group->_unread = item.unread;
            group->_at_me = item.at_me;
            data = group->_chat_thread;
        } else {
            auto info = _friend_map.value(item.peer_uid);
            if (!info)
                continue; //没有这个人的资料，会话行渲染不出来
            info->_chat_thread->_thread_id = item.thread_id;
            info->_last_time = item.last_time;
            info->_last_msg = item.last_text; //模型在窗口为空时用它兜底
            data = info->_chat_thread;
        }
        if (!data)
            continue;
        data->_thread_id = item.thread_id;
        data->_pinned = item.pinned;
        //群免打扰来自 grp，不覆盖；thread.muted 只服务单聊
        data->_muted = item.thread_type == static_cast<int>(ThreadType::Group) ? false : item.muted;
        data->_visibility = item.visibility;
        if (item.visibility == ThreadVisibility::Hidden) {
            data->_hidden_after_id = item.hidden_after_id;
            //库里没有记录位置时，用已经保存的消息确定隐藏边界。
            if (data->_hidden_after_id < 0) {
                data->_hidden_after_id = store->LastKnownMessageId(item.thread_id);
                store->SaveThreadFlags(item.thread_id, data->_pinned, data->_muted,
                    item.visibility, data->_hidden_after_id);
            }
        }
        const auto draft = decodeDraft(item.draft);
        data->_draft_preview = draftPreview(draft);
        data->_draft_activity = draft.value("edited_at").toLongLong();
        if (item.unread > 0)
            _unread[item.thread_id] = item.unread;
        if (item.at_me)
            _at_me_threads.insert(item.thread_id);

        //预览只放形状，不读资源、不触发下载；真正打开会话时再按窗口取消息
        if (!item.last_text.isEmpty() || item.last_type != 0) {
            auto message = std::make_shared<TextChatData>(QString(), item.last_text,
                item.last_sender, item.peer_uid, 0, item.thread_id, ChatMessageStatus::Sent);
            message->_msg_type = static_cast<ChatMsgType>(item.last_type);
            message->_time = item.last_time;
            message->_file_name = item.last_name;
            message->_recalled = item.last_recalled;
            data->_chat_msgs.push_back(message);
        }
    }

    emit FriendListChanged(); //通知联系人列表刷新索引。
    emit GroupListChanged();
    emit UnreadChanged();
    emit FriendTagsChanged();
}

QVariantMap UserMgr::ThreadDraft(qint64 thread_id) const
{
    return decodeDraft(LocalStore::GetInstance()->LoadDraft(thread_id));
}

void UserMgr::SetThreadDraft(qint64 thread_id, QVariantMap draft)
{
    if (thread_id <= 0)
        return;
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    auto previous = ThreadDraft(thread_id);
    previous.remove("edited_at");
    const QString preview = draftPreview(draft);
    if (preview.isEmpty())
        draft.clear(); //清空草稿。
    auto data = findThreadData(thread_id);
    if (draft == previous && (!data || data->_draft_preview == preview))
        return;
    //记录本次处理的时刻，用于下面的比较或入库。
    const qint64 now = preview.isEmpty() ? 0 : QDateTime::currentMSecsSinceEpoch();
    const QString value = draft.isEmpty() ? QString() : [&] {
        draft.insert("edited_at", now); //登记到草稿。
        return QString::fromUtf8(QJsonDocument::fromVariant(draft).toJson(QJsonDocument::Compact));
    }();
    LocalStore::GetInstance()->SaveThreadDraft(thread_id, value);
    if (data) {
        data->_draft_preview = preview;
        data->_draft_activity = now;
        emit ThreadStateChanged(thread_id);
    }
}

//换账号或返回登录时清空全部会话数据；模型通过成对的 AboutToChange/Changed 重建
void UserMgr::ClearSession()
{
    std::lock_guard<std::recursive_mutex> lock(_mtx);
    emit SessionCleared(); //在 uid 被清掉之前通知，业务层还能按旧账号删除半截文件
    //先关库再清内存：换账号时旧连接必须释放，否则下一次 Open 会沿用上一个账号的库
    LocalStore::GetInstance()->Close();
    const bool hadIcon = !GetIcon().isEmpty();
    emit ApplyListAboutToChange();
    emit FriendListAboutToChange();
    _user_info.reset();
    _token.clear(); //清空登录令牌。
    _localIcon.clear();
    _apply_list.clear(); //清空好友申请列表。
    _friend_list.clear(); //清空好友索引。
    _friend_map.clear(); //清空好友索引。
    _friend_sync_changes.reset();
    _group_list.clear(); //清空群聊索引。
    _group_map.clear(); //清空群聊索引。
    _pending_private_chats.clear();
    _uploads.clear(); //清空上传任务表。
    _downloads.clear(); //清空下载任务。
    _upload_paused = false;

    emit ApplyListChanged(); //通知界面重新读取申请列表。
    emit FriendListChanged(); //通知联系人列表刷新索引。
    emit GroupListChanged();
    emit FriendTagsChanged(); //换账号后筛选条不能留着上一个账号的标签
    _unread.clear(); //未读属于上一次登录，换账号必须清掉
    _at_me_threads.clear();
    _active_thread = 0;
    _window_thread = 0; //重置消息窗口所属会话。
    _window_has_newer = false; //重置窗口后面是否还有消息。
    emit UnreadChanged();
    if (hadIcon)
        emit UserIconChanged();
}
