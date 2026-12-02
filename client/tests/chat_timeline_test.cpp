#include <memory>
#include <QAbstractListModel>
#include <QByteArray>
#include <QCoreApplication>
#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickView>
#include <QSignalSpy>
#include <QtTest>
#include <QUrl>
#include <QVariant>
#include <QVector>
#include <QWheelEvent>

//用确定的消息序列检查跟随最新、上拉补页和搜索定位时的滚动位置。

namespace {

class Messages : public QAbstractListModel
{
public:
    enum { Serial = Qt::UserRole + 1 };

    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : rows.size(); //只有顶层行可被列表读取，非顶层索引不提供行数。
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        //根据当前数据是否可用，选择实际值或默认结果。
        return index.isValid() && role == Serial ? QVariant(rows.at(index.row())) : QVariant();
    }

    //这里定义 QML 委托可以读取的字段名称。
    QHash<int, QByteArray> roleNames() const override { return {{Serial, "serial"}}; }

    void insert(int index, int first, int count)
    {
        beginInsertRows({}, index, index + count - 1);
        for (int offset = 0; offset < count; ++offset)
            rows.insert(index + offset, first + offset); //登记到查询结果。
        endInsertRows();
    }

private:
    QVector<int> rows;
};

} // namespace

class ChatTimelineTest : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();
    void followsLatestUntilUserScrollsAway();
    void prependingHistoryKeepsVisibleAnchor();
    void searchResultCanContinueToNewerPages();
    void unreadBookmarkKeepsHistoryVisible();
    void providePage(bool older);

private:
    std::unique_ptr<Messages> messages;
    std::unique_ptr<QQuickView> view;
    QQuickItem *timeline = nullptr;

    bool atHistoryEnd() const;
    QQuickItem *rowAt(int row) const;
    void scroll(int delta);
};

void ChatTimelineTest::init()
{
    messages = std::make_unique<Messages>();
    messages->insert(0, 100, 80);
    view = std::make_unique<QQuickView>();
    view->setResizeMode(QQuickView::SizeRootObjectToView);
    view->resize(600, 420); //调整缓冲或结果的大小。
    auto makeComponent = [this](const QByteArray &source) {
        auto *component = new QQmlComponent(view->engine(), view.get());
        component->setData(source, QUrl());
        return component;
    };
    //测试模型提供序号，轻量委托模拟不同高度的消息。
    auto *delegate = makeComponent(
        "import QtQuick\nItem { required property int serial; width: 600; height: 25 + serial % 7 * 11 }");
    auto *header = makeComponent("import QtQuick\nItem { height: 24 }");
    auto *footer = makeComponent("import QtQuick\nItem { height: 18 }");
    QVERIFY2(delegate->isReady(), qPrintable(delegate->errorString()));
    view->setInitialProperties({
        {"width", 600},
        {"height", 420},
        {"spacing", 14},
        {"delegate", QVariant::fromValue(delegate)},
        {"header", QVariant::fromValue(header)},
        {"footer", QVariant::fromValue(footer)},
        {"model", QVariant::fromValue(messages.get())},
    });
    view->setSource(QUrl::fromLocalFile(QStringLiteral(YUNJIAN_TIMELINE_FILE))); //设置预览或加载来源。
    QVERIFY2(view->rootObject(), qPrintable(view->errors().value(0).toString()));
    timeline = view->rootObject();
    QCOMPARE(timeline->property("count").toInt(), 80);
    QVERIFY(connect(timeline, SIGNAL(pageRequested(bool)), this, SLOT(providePage(bool))));
    view->show();
    QVERIFY(QTest::qWaitForWindowExposed(view.get()));
    QVERIFY(QMetaObject::invokeMethod(timeline, "resetPosition"));
    QTRY_VERIFY(timeline->property("following").toBool());
    QTRY_VERIFY(atHistoryEnd());
}

void ChatTimelineTest::cleanup()
{
    timeline = nullptr;
    view.reset();
    messages.reset(); //释放这批消息。
}

bool ChatTimelineTest::atHistoryEnd() const
{
    QVariant result;
    return QMetaObject::invokeMethod(timeline, "atHistoryEnd", Q_RETURN_ARG(QVariant, result)) &&
           result.toBool();
}

QQuickItem *ChatTimelineTest::rowAt(int row) const
{
    //用 Qt 的方法按行取委托。没有被实例化的行可能取不到对象。
    QQuickItem *item = nullptr;
    QMetaObject::invokeMethod(
        timeline, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, row));
    return item;
}

void ChatTimelineTest::scroll(int delta)
{
    const QPointF position(300, 100); //在列表内容区域发送滚轮事件，让视图自己更新位置。
    QWheelEvent event(position, view->mapToGlobal(position.toPoint()), {}, QPoint(0, delta),
        Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(view.get(), &event);
}

void ChatTimelineTest::followsLatestUntilUserScrollsAway()
{
    messages->insert(80, 180, 1);
    QTRY_VERIFY(atHistoryEnd());
    scroll(120);
    QTRY_VERIFY(!timeline->property("following").toBool());
    const qreal oldY = timeline->property("contentY").toReal();

    messages->insert(81, 181, 1);
    QTRY_COMPARE(timeline->property("pendingNew").toInt(), 1);
    QVERIFY(timeline->property("contentY").toReal() <= oldY + 2);

    QVERIFY(QMetaObject::invokeMethod(timeline, "followLatest"));
    QTRY_VERIFY(timeline->property("readingLatest").toBool());
    QTRY_VERIFY(atHistoryEnd());
    QCOMPARE(timeline->property("pendingNew").toInt(), 0);
}

void ChatTimelineTest::prependingHistoryKeepsVisibleAnchor()
{
    QVERIFY(QMetaObject::invokeMethod(timeline, "reveal", Q_ARG(QVariant, QVariant(4))));
    QTRY_COMPARE(timeline->property("requestedPosition").toInt(), -1);
    QTRY_VERIFY(rowAt(4));
    const qreal offset = rowAt(4)->y() - timeline->property("contentY").toReal();
    timeline->setProperty("hasOlder", true);
    QSignalSpy pages(timeline, SIGNAL(pageRequested(bool)));
    QVERIFY(pages.isValid());

    QVERIFY(QMetaObject::invokeMethod(timeline, "requestPage", Q_ARG(QVariant, QVariant(true))));
    QCOMPARE(pages.size(), 1); //检查本地记录保留的消息条数。
    QCOMPARE(pages.first().first().toBool(), true);
    QTRY_VERIFY(rowAt(24));
    QCOMPARE(rowAt(24)->property("serial").toInt(), 104);
    QVERIFY(qAbs(rowAt(24)->y() - timeline->property("contentY").toReal() - offset) < 2);
}

void ChatTimelineTest::searchResultCanContinueToNewerPages()
{
    timeline->setProperty("hasNewer", true);
    QVERIFY(QMetaObject::invokeMethod(timeline, "reveal", Q_ARG(QVariant, QVariant(70))));
    QTRY_COMPARE(timeline->property("requestedPosition").toInt(), -1);
    QTRY_VERIFY(rowAt(70));
    QVERIFY(!atHistoryEnd());
    QVERIFY(!timeline->property("readingLatest").toBool());
    const qreal oldY = timeline->property("contentY").toReal();

    QSignalSpy pages(timeline, SIGNAL(pageRequested(bool)));
    QVERIFY(pages.isValid());
    QVERIFY(QMetaObject::invokeMethod(timeline, "flick", Q_ARG(qreal, 0), Q_ARG(qreal, -2400)));
    QTRY_COMPARE_WITH_TIMEOUT(pages.size(), 1, 3500); //检查本地记录保留的消息条数。
    QVERIFY(timeline->property("contentY").toReal() > oldY);
    QCOMPARE(pages.first().first().toBool(), false);
    QVERIFY(!timeline->property("hasNewer").toBool());
    QCOMPARE(timeline->property("count").toInt(), 100);
}

void ChatTimelineTest::providePage(bool older)
{
    //分页信号同步返回后，列表立即校正锚点。
    messages->insert(older ? 0 : messages->rowCount(), older ? 0 : 500, 20);
    timeline->setProperty(older ? "hasOlder" : "hasNewer", false);
}

void ChatTimelineTest::unreadBookmarkKeepsHistoryVisible()
{
    QVERIFY(QMetaObject::invokeMethod(timeline, "openAtBookmark", Q_ARG(QVariant, QVariant(35))));
    QTRY_COMPARE(timeline->property("requestedPosition").toInt(), -1);
    QTRY_VERIFY(rowAt(35));
    QVERIFY(!timeline->property("readingLatest").toBool());

    QVERIFY(QMetaObject::invokeMethod(timeline, "openAtBookmark", Q_ARG(QVariant, QVariant(79))));
    QTRY_VERIFY(timeline->property("readingLatest").toBool());
    QTRY_VERIFY(atHistoryEnd());
}

QTEST_MAIN(ChatTimelineTest)

#include "chat_timeline_test.moc"
