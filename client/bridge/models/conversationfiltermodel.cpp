#include "conversationfiltermodel.h"

#include "conversationmodel.h"

#include <QAbstractItemModel>
#include <QObject>
#include <QString>

//在完整会话表上按会话名和最新预览做本地筛选，不更改会话原顺序和选择数据。

ConversationFilterModel::ConversationFilterModel(QObject *parent) : QSortFilterProxyModel(parent)
{
    setDynamicSortFilter(true);
    //过滤后行数变化要通知 QML 的计数与“没有找到”提示
    connect(this, &QAbstractItemModel::rowsInserted, this, &ConversationFilterModel::countChanged);
    connect(this, &QAbstractItemModel::rowsRemoved, this, &ConversationFilterModel::countChanged);
    connect(this, &QAbstractItemModel::modelReset, this, &ConversationFilterModel::countChanged);
    connect(this, &QAbstractItemModel::layoutChanged, this, &ConversationFilterModel::countChanged);
}

void ConversationFilterModel::setSource(ConversationModel *source)
{
    setSourceModel(source);
    const auto roles = source->roleNames();
    _nameRole = roles.key("displayName");
    _textRole = roles.key("lastText");
    emit countChanged();
}

int ConversationFilterModel::count() const
{
    return rowCount(); //代理模型的顶层行就是会话搜索结果。
}

QString ConversationFilterModel::filterText() const
{
    return _filter;
}

void ConversationFilterModel::setFilterText(const QString &text)
{
    if (_filter == text)
        return;
    _filter = text;
    invalidateFilter();
    emit filterTextChanged();
}

bool ConversationFilterModel::filterAcceptsRow(
    int source_row, const QModelIndex &source_parent) const
{
    const QString keyword = _filter.trimmed();
    if (!sourceModel())
        return true;
    const QModelIndex idx = sourceModel()->index(source_row, 0, source_parent);
    //默认只展示可见会话，输入关键词后也匹配隐藏的会话。
    if (keyword.isEmpty())
        return !idx.data(ConversationModel::HiddenRole).toBool();
    const QString name = idx.data(_nameRole).toString();
    const QString text = idx.data(_textRole).toString();
    return name.contains(keyword, Qt::CaseInsensitive) ||
           text.contains(keyword, Qt::CaseInsensitive);
}
