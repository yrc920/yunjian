#ifndef APPLYLISTMODEL_H
#define APPLYLISTMODEL_H

#include <QAbstractListModel>
#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QtQml/qqmlregistration.h>
#include <QVariant>

//好友申请列表模型
class ApplyListModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY countChanged)

public:
    enum Roles {
        UidRole = Qt::UserRole + 1,
        NameRole,
        NickRole,
        DisplayNameRole, //昵称优先、回落用户名；申请阶段还没有备注
        IconRole,
        DescRole,
        StatusRole,
        DirectionRole, //0 别人申请我，1 我申请别人
    };

    explicit ApplyListModel(QObject *parent = nullptr);

    //顶层每行是一条好友申请，包括发出与收到两个方向。
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    //按行和角色读取申请对象，方向和状态用于选择申请操作。
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int pendingCount() const; //未处理的申请数，用于侧边栏红点

    Q_INVOKABLE QVariantMap get(int row) const;

signals:
    void countChanged();

private:
    void onApplyListChanged();
};

#endif // APPLYLISTMODEL_H
