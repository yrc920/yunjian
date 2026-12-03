#ifndef CONVERSATIONFILTERMODEL_H
#define CONVERSATIONFILTERMODEL_H

#include <QObject>
#include <QSortFilterProxyModel>
#include <QString>
#include <QtQml/qqmlregistration.h>

class ConversationModel;

//默认隐藏整理过的会话。输入关键词后查询所有可打开的会话名和最新预览。
//聊天窗口绑这个代理；转发弹层仍读完整的 ConversationModel，
//因此筛选不会让“可转发的会话”变少。
class ConversationFilterModel : public QSortFilterProxyModel
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(QString filterText READ filterText WRITE setFilterText NOTIFY filterTextChanged)

public:
    explicit ConversationFilterModel(QObject *parent = nullptr);

    void setSource(ConversationModel *source);

    int count() const;
    QString filterText() const;
    void setFilterText(const QString &text);

signals:
    void countChanged();
    void filterTextChanged();

protected:
    bool filterAcceptsRow(int source_row, const QModelIndex &source_parent) const override;

private:
    QString _filter; //搜索框里的会话筛选词。
    int _nameRole = 0; //源模型显示名的角色编号。
    int _textRole = 0; //源模型最近一条消息预览的角色编号。
};

#endif // CONVERSATIONFILTERMODEL_H
