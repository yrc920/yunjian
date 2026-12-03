#ifndef CONVERSATIONMODEL_H
#define CONVERSATIONMODEL_H

#include <memory>
#include <QAbstractListModel>
#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>
#include <QVariant>
#include <QVector>
#include <vector>

struct FriendInfo;
struct GroupInfo;

//会话列表模型：把单聊与群聊合成一张按最近消息排序的表
//各行保存定位键、排序和可见性；显示字段从 UserMgr 读取。
//单聊和群聊共用列表。解除好友关系后，已有的单聊仍能显示。
class ConversationModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    //常规列表中的会话数，用于标题计数和空态。
    Q_PROPERTY(int activeCount READ activeCount NOTIFY countChanged)

public:
    enum Roles {
        KindRole = Qt::UserRole + 1, //1 单聊 / 2 群聊
        ThreadIdRole,
        UidRole, //单聊对方 uid，群聊为 0
        DisplayNameRole,
        AvatarRole, //群聊为空，界面按名字首字兜底
        InitialRole,
        LastTextRole,
        LastTimeRole,
        UnreadRole,
        MutedRole, //群免打扰：行内不显示红点数字
        AtMeRole, //群未读里有人 @我
        MemberCountRole,
        SubtitleRole, //群聊显示"3 人"，单聊为空
        FriendRole, //单聊：是否仍是好友；群聊恒为 false
        LeftStateRole, //群聊：0 正常 / 1 被移出 / 2 已解散；单聊恒为 0
        PinnedRole, //本机置顶：排在普通会话前
        DraftRole, //草稿纯文本：会话行用它替代最后一条消息
        HiddenRole, //隐藏的会话可以通过关键词查找。
    };

    explicit ConversationModel(QObject *parent = nullptr);

    //返回包含隐藏会话的源模型行数。
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    //依据索引向 UserMgr 读取预览、头像和时间。
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    int activeCount() const;

    Q_INVOKABLE int indexOfThread(qint64 thread_id) const; //按 thread 找行号，找不到返回 -1
    Q_INVOKABLE QVariantMap get(int row) const;

signals:
    void countChanged();

private:
    struct Row {
        int kind = 1;
        int uid = 0;
        qint64 thread = 0;
        bool pinned = false;
        bool hidden = false; //正常列表隐藏这行，搜索仍可匹配。
    };

    //按置顶优先、最后一条消息时间倒序；没有消息的会话排最后，相同时间保持原顺序
    void rebuild();
    void refreshRow(int row);
    QVector<Row> computeRows() const;
    qint64 lastMessageTime(const Row &row) const;
    qint64 lastMessageTime(const std::shared_ptr<FriendInfo> &info) const;
    qint64 lastMessageTime(const std::shared_ptr<GroupInfo> &info) const;
    int indexOfRow(const Row &row) const;
    int indexOfThreadInternal(qint64 thread_id) const;
    QString lastText(const std::shared_ptr<FriendInfo> &info) const;
    QString lastText(const std::shared_ptr<GroupInfo> &info) const;

    QVector<Row> _rows; //按置顶和最近活动排序的会话引用。
};

#endif // CONVERSATIONMODEL_H
