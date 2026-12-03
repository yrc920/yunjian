#ifndef LOCALSTORE_H
#define LOCALSTORE_H

#include "core/singleton.h"

#include <memory>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

enum class ThreadVisibility;

//本地缓存库：会话、消息、好友、群与成员的 SQLite 持久化
//服务端仍是唯一权威：这里只保存"已经拿到过的数据"，用于重启后立刻可读、
//断线可翻历史、登录只拉增量。库文件按账号隔离，损坏时删掉重同步即可。
//连接只允许在创建它的线程（主线程）使用，Qt 的 QSqlDatabase 不支持跨线程。

//一条消息在库里的形态：字段与 TextChatData 一一对应，瞬态字段（传输进度、
//本地路径）不入库，读回时由 ChatService 按资源名重新推导
struct StoredMessage {
    qint64 server_id = 0; //服务端消息号，未回执时为 0
    QString client_msg_id;
    qint64 thread_id = 0;
    int sender_id = 0;
    int recv_id = 0;
    int msg_type = 0;
    QString content;
    QString mentions;
    qint64 created_at = 0;
    int status = 1;
    bool is_read = false;
    bool recalled = false;
    QString recalled_text;
    QString resource_name;
    QString resource_md5;
    bool resource_ready = true;
    QString file_name;
    qint64 file_size = 0;
    QString thumb_name;
};

//消息搜索结果：消息本体加上它所属会话的类型与单聊对方
struct MessageSearchHit {
    StoredMessage message;
    int thread_type = 1;
    int peer_uid = 0;
};

//会话行：last_* 是列表预览的冗余字段，避免启动时为每个会话各查一次消息
struct StoredThread {
    qint64 thread_id = 0;
    int thread_type = 1;
    int peer_uid = 0;
    qint64 last_time = 0;
    QString last_text;
    int last_type = 0;
    int last_sender = 0;
    QString last_name;
    int unread = 0;
    bool at_me = false;
    bool last_recalled = false;
    QString draft;
    qint64 sync_cursor = 0;
    bool pinned = false; //本机置顶。
    bool muted = false;
    ThreadVisibility visibility{}; //本机可见性，默认显示。
    qint64 hidden_after_id = -1; //未记录隐藏位置时，用本机已知的最大消息号。
};

struct StoredFriend {
    int uid = 0;
    QString name;
    QString nick;
    QString remark;
    QString icon;
    int sex = 0;
    QString signature;
    bool is_friend = true;
    qint64 added_at = 0;
    QStringList tags;
};

struct StoredGroup {
    qint64 thread_id = 0;
    QString name;
    QString notice;
    int owner_id = 0;
    int my_role = 0;
    QString my_nick;
    bool muted = false;
    int left_state = 0;
    int member_count = 0;
    qint64 created_at = 0;
};

struct StoredMember {
    qint64 thread_id = 0;
    int uid = 0;
    int role = 0;
    QString group_nick;
    qint64 joined_at = 0;
    QString name;
    QString nick;
    QString icon;
    int sex = 0;
};

class LocalStore : public Singleton<LocalStore>
{
public:
    friend class Singleton<LocalStore>;
    ~LocalStore(); //析构前关闭账号缓存的数据库连接。

    //按账号打开 users/<uid>/chat.db；重复调用同一个 uid 直接复用连接
    bool Open(int uid);
    void Close(); //退出前调用：先 checkpoint 再关连接，避免 -wal 里留下数据
    bool IsOpen() const; //连接可用且数据结构已经准备好时返回 true。
    //当前连接所属账号。未打开时取 0。
    int OwnerUid() const { return _uid; }
    //返回当前账号的缓存库路径。
    QString DatabasePath() const { return _path; }

    //---- 会话 ----
    //保存消息前先保证所属会话存在，并补齐会话类型和私聊对端。
    void EnsureThread(qint64 thread_id, int thread_type, int peer_uid);
    //服务端只给出最后活动时间时用它：只前进不后退，避免把预览时间改小
    void SaveThreadTime(qint64 thread_id, qint64 last_time);
    //更新会话索引展示的最近消息预览，与分页消息窗口分开保存。
    void SaveThreadPreview(qint64 thread_id, qint64 last_time, const QString &text, int type,
        int sender, const QString &file_name, bool recalled = false);
    //按库里最后一条消息重算预览：撤回、删除之后会话行不能还显示旧内容
    void RefreshThreadPreview(qint64 thread_id);
    //同一次写入保存该会话的未读条数和提及标记。
    void SaveThreadUnread(qint64 thread_id, int unread, bool at_me);
    //保存输入框的 HTML，恢复时连同富文本格式一起装载。
    void SaveThreadDraft(qint64 thread_id, const QString &html);
    //一次写回本机会话设置及隐藏位置。
    void SaveThreadFlags(qint64 thread_id, bool pinned, bool muted, ThreadVisibility visibility,
        qint64 hidden_after_id);
    QVector<StoredThread> LoadThreads() const; //加载本机已有会话，供登录时恢复列表。
    QString LoadDraft(qint64 thread_id) const; //没有保存过草稿时返回空字符串。
    //读取最近已提交的消息或变更游标。空会话的起点是 0。
    qint64 SyncCursor(qint64 thread_id, bool changes = false) const;
    qint64 LastKnownMessageId(qint64 thread_id) const; //已落盘消息与同步游标中的最大消息号。
    bool ContainsMessage(qint64 message_id) const; //按服务端消息号判断本地是否已经有这条消息。
    //判断消息是否被用户在这台设备删除，同步时需要继续过滤它。
    bool IsMessageHidden(qint64 thread_id, const QString &client_id) const;

    //---- 消息 ----
    //一页消息与游标在同一个事务里提交：崩溃后不会出现"游标前进了、消息缺了一页"
    bool SaveMessages(qint64 thread_id, int thread_type, int peer_uid,
        const QVector<StoredMessage> &batch, qint64 cursor, bool changes = false);
    //保存一条实时消息或本地占位消息，不推进分页游标。
    void SaveMessage(qint64 thread_id, int thread_type, int peer_uid, const StoredMessage &message);
    //回执：把本地占位行补上服务端消息号；冲突说明同步先落了库，删掉本地占位即可
    void UpdateMessageAck(qint64 thread_id, const QString &client_msg_id, qint64 server_id,
        qint64 created_at, int status);
    //保存撤回状态和允许重新编辑的本机正文。
    void MarkRecalled(qint64 server_id, const QString &recalled_text);
    //更新该游标覆盖范围内本人发送的单聊消息。
    void MarkReadTo(qint64 thread_id, int self_uid, qint64 up_to_message_id);
    //按会话和客户端消息号删除本地单条记录。
    void DeleteMessage(qint64 thread_id, const QString &client_msg_id);
    //批量删除本机消息：优先按服务端消息号，未回执消息按客户端 ID；删完重算会话预览
    void DeleteMessages(
        qint64 thread_id, const QVector<qint64> &server_ids, const QStringList &client_ids);
    //清空一个会话的消息但保留游标：清完不会在下一次登录又被全量拉回来
    void ClearThreadMessages(qint64 thread_id);
    void ClearAllMessages(); //清空所有会话的消息，保留会话、好友、群与游标
    //取最近 limit 条（含未回执的本地消息），按消息号升序返回
    QVector<StoredMessage> LoadNewest(qint64 thread_id, int limit, bool *has_more) const;
    //按消息号向前或向后取一页，始终按升序返回
    QVector<StoredMessage> LoadPage(
        qint64 thread_id, qint64 anchor_id, int limit, bool older, bool *has_more) const;
    //本机已缓存文本消息的模糊搜索；thread_id 为 0 表示全部会话
    QVector<MessageSearchHit> SearchMessages(
        const QString &keyword, qint64 thread_id, int limit) const;
    //根据当前数据是否可用，选择实际值或默认结果。
    QString HistoryFilePath() const { return _db.isOpen() ? _db.databaseName() : QString(); }
    //在搜索线程另开数据库连接，只读取本机历史。
    static QVector<MessageSearchHit> SearchHistoryFile(
        const QString &path, const QString &keyword, qint64 threadId, int limit);

    //---- 好友与群 ----
    //写入或更新本机的一条联系人资料。
    void SaveFriend(const StoredFriend &item);
    void SaveFriends(const QVector<StoredFriend> &items); //批量保存联系人页，供下次启动恢复。
    void SetFriendActive(int uid, bool active); //删好友只置标志，历史会话仍可读
    void SaveFriendTags(int uid, const QStringList &tags); //整组替换 UID 对应的本机标签。
    //读取当前账号的联系人资料，包含有历史会话的已删好友。
    QVector<StoredFriend> LoadFriends() const;

    void SaveGroup(const StoredGroup &item); //保存群资料和当前账号在群里的设置。
    QVector<StoredGroup> LoadGroups() const; //恢复本机已知的群，包括只读的离群会话。
    //用完整群成员快照替换本机会话对应的成员表。
    void SaveMembers(qint64 thread_id, const QVector<StoredMember> &members);
    void SaveMember(const StoredMember &member); //更新单个成员的资料，不影响其他成员。
    QVector<StoredMember> LoadMembers() const; //读取已缓存的成员资料，供离线展示名称和头像。

private:
    LocalStore();

    bool openAt(int uid); //建立连接并设置 PRAGMA，不含建表
    bool migrate(); //按 user_version 应用结构变更
    bool createSchemaV1();
    bool upgradeSchemaV2();
    bool upgradeSchemaV3();
    bool upgradeSchemaV4();
    void applyPragmas(); //在建立连接后设置外键、WAL、等待时间和删除策略。
    //SQL 失败时把驱动给出的原始错误一起打出来：只打语句本身很难定位是语法还是约束
    static QVariant textValue(const QString &value);
    void logError(const QString &sql) const; //记录数据库连接最近一次错误，以及执行失败的 SQL。
    void logError(const QSqlQuery &query) const; //记录这次查询本身的错误与语句。

    QSqlDatabase _db; //创建它的线程独占使用此连接。
    QString _path; //当前账号缓存库路径，重建时作为备份来源。
    int _uid = 0; //正在访问的账号 UID。
    bool _ready = false; //数据库连接和表结构均可用。
};

#endif // LOCALSTORE_H
