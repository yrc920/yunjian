#include "bridge/models/conversationfiltermodel.h"
#include "bridge/models/conversationmodel.h"
#include "core/service/chatservice.h"
#include "core/service/groupservice.h"
#include "core/service/profileservice.h"
#include "core/service/sessionservice.h"
#include "core/state/chatdata.h"
#include "core/state/userdata.h"
#include "core/state/usermgr.h"
#include "core/store/autologinstore.h"
#include "core/store/cachekey.h"
#include "core/store/localstore.h"
#include "network/tcpmgr.h"
#include "protocol/Protocol.h"

#include <cstddef>
#include <memory>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>
#include <QtTest>
#include <QUuid>

//每个用例用独立 SQLite 账号数据，验证恢复、分页、游标与消息状态。

class LocalStoreTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanupTestCase();
    void pagesAndSearchUseMessageIds();
    void cacheEncryptsPagesAndMigratesPlaintext(); //确认主库与日志不再暴露正文。
#ifdef Q_OS_MACOS
    void cacheKeepsLegacyDatabaseWhenKeyIsMissing(); //旧钥匙串库留在原处，新库仍可持久化。
#endif
    void attachmentsSurviveSwitchingWindows(); //切换窗口后仍可更新上传状态并落库。
    void imageHistoryUsesResourceName(); //服务端历史与本机保存的图片使用同一资源名。
    void liveDeliveryDoesNotMoveSyncCursor();
    void readReceiptSurvivesReplay();
    void localDeleteSurvivesNewSync();
    void recalledAttachmentStaysHiddenDuringReplay();
    void clearingHistoryKeepsAccountCursor();
    void sendingAndAcknowledgedRowsMerge();
    void groupSystemMessageMergesWithHistory();
    void autoLoginKeepsTokenWithoutCachedRoutes();
    void threadSnapshotKeepsFriendWhenContactsArriveLater();
    void friendApprovalSavesAndPublishesFirstTag(); //覆盖首次入库与会话摘要先到的两条路径。
    void friendPagesKeepLiveChanges(); //好友通过、改标签和删除与旧页交错时，保留最新状态。
    void friendRemarkIgnoresEarlierReply(); //迟到的成功回包不能结束新的编辑。
    void groupSnapshotRefreshesInfoAndSavesLocalFlags(); //空群也能保存本机设置。
    void hiddenConversationStaysSearchableAfterRestart(); //覆盖隐藏与删除不同的本机语义。
    void hiddenConversationReturnsForMessagesReceivedWhileAway(); //重连时区分旧消息和新消息。
    void muteStateFollowsLocalSettingsAndGroupReplies(); //核对两个来源的刷新和落盘。

private:
    QString testRoot;
    int account = 0;
    LocalStore *store = nullptr;

    static StoredMessage message(qint64 id, int sender = 10, const QString &text = {});
};

StoredMessage LocalStoreTest::message(qint64 id, int sender, const QString &text)
{
    StoredMessage result;
    result.server_id = id;
    result.client_msg_id = QString::number(id);
    result.sender_id = sender;
    result.content = text;
    result.created_at = id;
    return result;
}

void LocalStoreTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("YunJianTests"));
    QCoreApplication::setApplicationName(QUuid::createUuid().toString(QUuid::WithoutBraces));
    testRoot = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QVERIFY(!testRoot.isEmpty());
    store = LocalStore::GetInstance().get();
}

void LocalStoreTest::init()
{
    //每个用例换一个 UID 开库，前一条用例里的消息不会干扰结果。
    UserMgr::GetInstance()->ClearSession();
    QVERIFY(store->Open(++account));
}

void LocalStoreTest::cleanupTestCase()
{
    LocalStore::Destroy();
    if (!testRoot.isEmpty())
        QVERIFY(QDir(testRoot).removeRecursively());
}

void LocalStoreTest::pagesAndSearchUseMessageIds()
{
    store->SaveMessages(1, 1, 20,
        {message(1), message(2), message(3), message(4, 10, QStringLiteral("rate 100%_")),
            message(5, 10, QStringLiteral("rate 100AB")), message(6)},
        6);
    store->SaveMessage(2, 1, 30, message(7, 30, QStringLiteral("rate 100%_")));

    bool more = false;
    const auto before = store->LoadPage(1, 5, 2, true, &more); //按锚点从本机取一页历史。
    QCOMPARE(before.size(), 2); //检查本地记录保留的消息条数。
    QVERIFY(more);
    QCOMPARE(before.first().server_id, 3);
    QCOMPARE(before.last().server_id, 4);

    const auto after = store->LoadPage(1, 4, 3, false, &more);
    QCOMPARE(after.size(), 2); //检查本地记录保留的消息条数。
    QVERIFY(!more);
    QCOMPARE(after.first().server_id, 5);
    QCOMPARE(after.last().server_id, 6);

    const auto hits = store->SearchMessages(QStringLiteral("100%_"), 1, 10);
    QCOMPARE(hits.size(), 1);
    QCOMPARE(hits.first().message.server_id, 4);
    QCOMPARE(hits.first().peer_uid, 20);
    const auto fileHits =
        LocalStore::SearchHistoryFile(store->HistoryFilePath(), QStringLiteral("100%_"), 1, 10);
    QCOMPARE(fileHits.size(), 1);
    QCOMPARE(fileHits.first().message.server_id, 4);
}

void LocalStoreTest::cacheEncryptsPagesAndMigratesPlaintext()
{
    const auto path = store->HistoryFilePath();
    const QString secret = QStringLiteral("encrypted cache regression content");
    QVERIFY(store->SaveMessages(1, 1, 20, {message(1, 20, secret)}, 1));
    for (const auto &fileName : {path, path + QStringLiteral("-wal")}) {
        QFile file(fileName);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto bytes = file.readAll();
        QVERIFY(!bytes.isEmpty() && !bytes.contains(secret.toUtf8()));
        QVERIFY(!bytes.startsWith("SQLite format 3"));
    }
    Sqlite other;
    QVERIFY(!other.open(path, QByteArray(32, 'x'), true));
    QVERIFY(!other.open(path, {}, true));
    QCOMPARE(LocalStore::SearchHistoryFile(path, secret, 1, 10).size(), 1);

    store->Close();
    const int legacyUid = account + 1000;
    const QDir legacy(QDir(testRoot).filePath(QStringLiteral("users/%1").arg(legacyUid)));
    QVERIFY(QDir().mkpath(legacy.path()));
    const auto legacyPath = legacy.filePath(QStringLiteral("chat.db"));
    QVERIFY(other.open(legacyPath, {}));
    {
        SqlQuery query(other);
        QVERIFY(query.exec(QStringLiteral("CREATE TABLE fixture(value TEXT)")));
        QVERIFY(query.exec(QStringLiteral("INSERT INTO fixture VALUES ('keep me')")));
    }
    other.close();
    QVERIFY(store->Open(legacyUid));
    QVERIFY(other.open(legacyPath, LoadCacheKey(legacyPath, false), true));
    {
        SqlQuery query(other);
        QVERIFY(query.exec(QStringLiteral("SELECT value FROM fixture")) && query.next());
        QCOMPARE(query.value(0).toString(), QStringLiteral("keep me"));
    }
}

#ifdef Q_OS_MACOS
void LocalStoreTest::cacheKeepsLegacyDatabaseWhenKeyIsMissing()
{
    store->Close();
    const int legacyUid = account + 1000;
    const QDir dir(QDir(testRoot).filePath(QStringLiteral("users/%1").arg(legacyUid)));
    QVERIFY(QDir().mkpath(dir.path()));
    const auto oldPath = dir.filePath(QStringLiteral("chat.db"));
    const QByteArray oldKey(32, 'x');
    Sqlite old;
    QVERIFY(old.open(oldPath, oldKey));
    QVERIFY(SqlQuery(old).exec(QStringLiteral("CREATE TABLE original(value TEXT)")));
    old.close();

    QVERIFY(store->Open(legacyUid));
    const auto newPath = dir.filePath(QStringLiteral("chat-local.db"));
    QCOMPARE(store->HistoryFilePath(), newPath);
    const auto permissions = QFileInfo(newPath + QStringLiteral(".key")).permissions();
    QVERIFY(permissions & QFile::ReadOwner);
    QVERIFY(!(permissions & (QFile::ReadGroup | QFile::ReadOther)));
    QVERIFY(store->SaveMessages(1, 1, 20, {message(1, 20, QStringLiteral("new cache"))}, 1));
    store->Close();

    QVERIFY(store->Open(legacyUid));
    QCOMPARE(store->SearchMessages(QStringLiteral("new cache"), 1, 5).size(), 1);
    QVERIFY(old.open(oldPath, oldKey, true));
    QVERIFY(SqlQuery(old).exec(QStringLiteral("SELECT value FROM original")));
}
#endif

void LocalStoreTest::attachmentsSurviveSwitchingWindows()
{
    auto mgr = UserMgr::GetInstance();
    mgr->SetUserInfo(std::make_shared<UserInfo>(account, "Self", "", "", 0));
    constexpr qint64 first = 60;
    constexpr qint64 second = 61;
    mgr->AppendChatThreads({QJsonObject{{"uid", 22}, {"thread_id", first}, {"is_friend", true}},
        QJsonObject{{"uid", 23}, {"thread_id", second}, {"is_friend", true}}});
    const ConversationRef conv{first, ThreadType::Private, 22};
    auto chat = ChatService::GetInstance();
    chat->OpenWindow(first);
    auto outgoing = std::make_shared<TextChatData>("photo", QString(), account, 22, 0, first);
    outgoing->_msg_type = ChatMsgType::Image;
    outgoing->_resource_name = QStringLiteral("photo.png");
    outgoing->_resource_ready = false;
    outgoing->_transfer_state = ResourceTransferState::Uploading;
    outgoing->_imageSource = QStringLiteral("file:///test/image.jpg");
    QVERIFY(mgr->AppendChatMsgs(conv, {outgoing}));

    chat->OpenWindow(second);
    chat->OpenWindow(first);
    QVERIFY(mgr->ThreadData(first)->_chat_msgs.back() == outgoing);

    auto received = std::make_shared<TextChatData>("photo", "peer text", 22, account, 26,
        first, ChatMessageStatus::Unread);
    QVERIFY(mgr->AppendChatMsgs(conv, {received}));
    QCOMPARE(mgr->ThreadData(first)->_chat_msgs.size(), std::size_t{2});
    mgr->UpdateChatMessage(conv, "photo", 27, ChatMessageStatus::Sending);
    mgr->MarkMessagesReadTo(first, 27);
    QCOMPARE(outgoing->_status, ChatMessageStatus::Sending);

    //在旧消息窗口中完成上传。回到最新时应从库里读到完成和已读状态。
    mgr->SetThreadWindow(first, {}, true);
    mgr->UpdateUploadProgress("photo", 500, 1000);
    QCOMPARE(outgoing->_transferProgress, 50);
    mgr->FinishResourceUpload("photo");
    QCOMPARE(outgoing->_status, ChatMessageStatus::Read);
    chat->OpenWindow(first);
    const auto rows = store->LoadNewest(first, 10, nullptr);
    QCOMPARE(rows.size(), 2);
    QVERIFY(rows.last().resource_ready);
    QCOMPARE(rows.last().status, static_cast<int>(ChatMessageStatus::Read));
}

void LocalStoreTest::imageHistoryUsesResourceName()
{
    auto mgr = UserMgr::GetInstance();
    mgr->SetUserInfo(std::make_shared<UserInfo>(account, "Self", "", "", 0));
    const QString name = QStringLiteral("test-photo.png");
    const QString cache = UserMgr::ChatImagePath(name);
    QVERIFY(QDir().mkpath(QFileInfo(cache).absolutePath()));
    QImage image(32, 32, QImage::Format_RGB32);
    image.fill(Qt::red);
    QVERIFY(image.save(cache));

    StoredMessage row = message(42, account, name);
    row.thread_id = 16;
    row.msg_type = static_cast<int>(ChatMsgType::Image);
    const auto chat = ChatService::GetInstance();
    const auto cached = chat->MessageFromStored(row, account);
    QCOMPARE(cached->_resource_name, name);
    QCOMPARE(cached->_local_path, cache);
    QVERIFY(!cached->_imageSource.isEmpty());

    //新设备无本机文件时，历史仍可按服务端提供的图片名排队下载。
    row.sender_id = 22;
    const auto remote = chat->MessageFromStored(row, account);
    QCOMPARE(remote->_resource_name, name);
    QCOMPARE(remote->_transfer_state, ResourceTransferState::Downloading);
    mgr->ClearSession();
}

void LocalStoreTest::liveDeliveryDoesNotMoveSyncCursor()
{
    store->SaveMessages(1, 1, 20, {message(1), message(2)}, 2);
    store->SaveMessage(1, 1, 20, message(4));
    QCOMPARE(store->SyncCursor(1), 2);

    store->SaveMessages(1, 1, 20, {message(3), message(4)}, 4);
    QCOMPARE(store->SyncCursor(1), 4);
    bool more = false;
    const auto loaded = store->LoadNewest(1, 10, &more);
    QCOMPARE(loaded.size(), 4);
    QCOMPARE(loaded.at(2).server_id, 3);
}

void LocalStoreTest::readReceiptSurvivesReplay()
{
    store->SaveMessages(1, 1, 20, {message(1), message(2, 20), message(3)}, 3);
    store->MarkReadTo(1, 10, 2);
    store->SaveMessage(1, 1, 20, message(1));

    bool more = false;
    const auto loaded = store->LoadNewest(1, 10, &more);
    QCOMPARE(loaded.size(), 3); //检查本地记录保留的消息条数。
    QVERIFY(loaded.at(0).is_read);
    //确认返回的是这次操作对应的业务结果。
    QCOMPARE(loaded.at(0).status, static_cast<int>(ChatMessageStatus::Read));
    QVERIFY(!loaded.at(1).is_read);
    QVERIFY(!loaded.at(2).is_read);
}

void LocalStoreTest::clearingHistoryKeepsAccountCursor()
{
    //先让会话有一条已同步消息，再验证清记录只清内容。
    store->SaveMessages(1, 1, 20, {message(1)}, 1);
    store->SaveMessage(1, 1, 20, message(2));
    store->ClearThreadMessages(1);
    QCOMPARE(store->SyncCursor(1), 2);

    const int originalAccount = store->OwnerUid();
    QVERIFY(store->Open(originalAccount + 100));
    QCOMPARE(store->SyncCursor(1), 0);
    QVERIFY(store->Open(originalAccount));
    QCOMPARE(store->SyncCursor(1), 2);
    bool more = false;
    QVERIFY(store->LoadNewest(1, 10, &more).isEmpty());
}

void LocalStoreTest::localDeleteSurvivesNewSync()
{
    auto pending = message(10, 20, QStringLiteral("file metadata"));
    pending.resource_ready = false;
    store->SaveMessage(1, 1, 20, pending);
    bool more = false;
    QCOMPARE(store->LoadNewest(1, 10, &more).first().resource_ready, false);
    store->DeleteMessages(1, {10}, {});
    QVERIFY(store->IsMessageHidden(1, pending.client_msg_id));
    pending.resource_ready = true;
    QVERIFY(store->SaveMessages(1, 1, 20, {pending}, 10));
    QCOMPARE(store->SyncCursor(1), 10);
    QVERIFY(store->LoadNewest(1, 10, &more).isEmpty());
}

void LocalStoreTest::recalledAttachmentStaysHiddenDuringReplay()
{
    auto original = message(8, 20, QStringLiteral("file metadata"));
    original.msg_type = static_cast<int>(ChatMsgType::File);
    original.resource_name = QStringLiteral("attachment.txt");
    original.file_name = original.resource_name;
    original.file_size = 25;
    QVERIFY(store->SaveMessages(1, 1, 20, {original}, 8));

    auto recalled = message(8, 20);
    recalled.recalled = true; //设置撤回标记。
    QVERIFY(store->SaveMessages(1, 1, 20, {recalled}, 3, true));
    store->SaveMessage(1, 1, 20, original);

    QCOMPARE(store->SyncCursor(1), 8);
    QCOMPARE(store->SyncCursor(1, true), 3);
    bool more = false;
    const auto loaded = store->LoadNewest(1, 10, &more);
    QCOMPARE(loaded.size(), 1); //检查本地记录保留的消息条数。
    QVERIFY(loaded.first().recalled);
    QVERIFY(loaded.first().content.isEmpty());
    QVERIFY(loaded.first().resource_name.isEmpty());
    QCOMPARE(loaded.first().file_size, 0);
}

void LocalStoreTest::sendingAndAcknowledgedRowsMerge()
{
    ChatThreadData thread;
    const auto pending = std::make_shared<TextChatData>(QStringLiteral("pending"),
        QStringLiteral("body"), 10, 20, 0, 1, ChatMessageStatus::Sending);
    const auto other = std::make_shared<TextChatData>(
        QStringLiteral("other"), QStringLiteral("other"), 20, 10, 9, 1, ChatMessageStatus::Unread);
    const auto ack = std::make_shared<TextChatData>(
        QStringLiteral("pending"), QStringLiteral("body"), 10, 20, 8, 1, ChatMessageStatus::Sent);
    thread.AppendMsgs({pending, other});
    QCOMPARE(thread._chat_msgs.back().get(), pending.get());
    thread.AppendMsgs({ack});
    QCOMPARE(thread._chat_msgs.size(), std::size_t{2}); //检查本地记录保留的消息条数。
    QCOMPARE(thread._chat_msgs.front().get(), pending.get());
    QCOMPARE(pending->_message_id, 8);
}

void LocalStoreTest::groupSystemMessageMergesWithHistory()
{
    const auto content = QStringLiteral("群主 创建了群聊");
    const auto live =
        std::make_shared<TextChatData>(QString{}, content, 10, 0, 8, 1, ChatMessageStatus::Sent);
    live->_msg_type = ChatMsgType::System;
    const auto history = std::make_shared<TextChatData>(*live);
    history->_msg_id = QStringLiteral("sys_group_created");
    const auto other = std::make_shared<TextChatData>(*history);
    other->_msg_id = QStringLiteral("sys_other_notice");
    other->_message_id = 9;

    ChatThreadData liveFirst;
    liveFirst.AppendMsgs({live});
    liveFirst.AppendMsgs({history, other});
    QCOMPARE(liveFirst._chat_msgs.size(), std::size_t{2});
    QCOMPARE(liveFirst._chat_msgs.front()->_message_id, 8);
    QCOMPARE(liveFirst._chat_msgs.back()->_message_id, 9);

    ChatThreadData historyFirst;
    historyFirst.AppendMsgs({history});
    historyFirst.AppendMsgs({live});
    QCOMPARE(historyFirst._chat_msgs.size(), std::size_t{1}); //检查本地记录保留的消息条数。
}

void LocalStoreTest::autoLoginKeepsTokenWithoutCachedRoutes()
{
    const QTemporaryDir settingsDir;
    QVERIFY(settingsDir.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());

    AutoLoginStore::Record input;
    input.Email = QStringLiteral("test@example.invalid");
    input.Info.Uid = 1;
    input.Info.Token = QStringLiteral("local-test-token");
    input.Info.Host = QStringLiteral("obsolete.example.invalid");
    input.Info.Port = QStringLiteral("8080");
    input.SavedAt = QDateTime::currentSecsSinceEpoch() - 6 * 24 * 3600;
    AutoLoginStore::Save(input);

    AutoLoginStore::Record loaded;
    QVERIFY(AutoLoginStore::Load(loaded));
    QCOMPARE(loaded.Info.Token, input.Info.Token);
    QVERIFY(loaded.Info.Host.isEmpty());

    input.SavedAt -= 2 * 24 * 3600;
    AutoLoginStore::Save(input);
    QVERIFY(!AutoLoginStore::Load(loaded));
    AutoLoginStore::Clear();
}

void LocalStoreTest::threadSnapshotKeepsFriendWhenContactsArriveLater()
{
    auto mgr = UserMgr::GetInstance();
    const QJsonObject thread{{"uid", 22}, {"name", "friend"}, {"thread_id", 451},
        {"thread_type", 1}, {"is_friend", true}};
    mgr->AppendChatThreads({thread});
    QVERIFY(mgr->CheckFriendById(22));

    const QJsonObject peer{{"uid", 22}, {"name", "friend"}, {"back", "colleague"},
        {"tags", QJsonArray{"work"}}};
    QSignalSpy relationChanged(mgr.get(), &UserMgr::FriendRelationChanged);
    mgr->AppendFriendList({peer});
    QCOMPARE(mgr->FriendCount(), 1);
    QCOMPARE(mgr->FriendAt(0)->_chat_thread->_thread_id, 451);
    QCOMPARE(mgr->FriendAt(0)->_back, QStringLiteral("colleague"));
    QCOMPARE(relationChanged.size(), 1); //当前会话能刷新从好友页补到的备注。
    mgr->AppendFriendList({peer});
    QCOMPARE(mgr->FriendCount(), 1);
    QCOMPARE(relationChanged.size(), 1);

    QSignalSpy profileChanged(mgr.get(), &UserMgr::FriendProfileChanged);
    auto refreshed = peer;
    refreshed["nick"] = "new nickname";
    refreshed["desc"] = "new signature";
    mgr->AppendFriendList({refreshed});
    QCOMPARE(profileChanged.size(), 1); //备注相同时，昵称和签名仍要通知打开的页面。
    QCOMPARE(mgr->FriendAt(0)->_desc, QStringLiteral("new signature"));
    mgr->ClearSession();
}

void LocalStoreTest::friendApprovalSavesAndPublishesFirstTag()
{
    auto mgr = UserMgr::GetInstance();
    auto tcp = TcpMgr::GetInstance();
    auto session = SessionService::GetInstance();
    QSignalSpy tagsChanged(mgr.get(), &UserMgr::FriendTagsChanged);
    QSignalSpy relationChanged(mgr.get(), &UserMgr::FriendRelationChanged);
    QSignalSpy approved(session.get(), &SessionService::friendApproved);
    QSignalSpy added(session.get(), &SessionService::friendAdded);

    //空联系人列表中收到第一次通过通知，首个标签应立即进入筛选项。
    constexpr int firstUid = 22;
    const QString firstTag = QStringLiteral("同事");
    auto first = std::make_shared<AuthRsp>(firstUid, "Alice", "", "", 0, 51);
    first->_back = QStringLiteral("项目搭档");
    first->_tags = {firstTag};
    emit tcp->sig_auth_rsp(first);
    QCOMPARE(approved.size(), 1);
    QCOMPARE(mgr->FriendCount(), 1);
    QCOMPARE(tagsChanged.size(), 1);
    QCOMPARE(mgr->AllTags(), QStringList{firstTag});

    //会话摘要先标记了好友，随后同意回包仍要合并资料，原有会话对象要保留。
    constexpr int secondUid = 23;
    constexpr qint64 secondThread = 52;
    mgr->AppendChatThreads({QJsonObject{{"uid", secondUid}, {"name", "Bob"},
        {"thread_id", secondThread}, {"thread_type", 1}, {"is_friend", true}}});
    const auto previous = mgr->GetFriendById(secondUid);
    QVERIFY(previous && previous->_is_friend);
    const QString secondTag = QStringLiteral("同学");
    auto second = std::make_shared<AuthRsp>(secondUid, "Bob", "", "", 0, secondThread);
    second->_back = QStringLiteral("老同学");
    second->_tags = {secondTag};
    emit tcp->sig_auth_friend_rsp(second);
    QCOMPARE(added.size(), 1);
    QCOMPARE(mgr->FriendCount(), 2);
    QVERIFY(mgr->GetFriendById(secondUid) == previous);
    QCOMPARE(previous->_back, second->_back);
    QCOMPARE(previous->_tags, second->_tags);
    QCOMPARE(relationChanged.last().at(0).toInt(), secondUid); //已打开的标题可立即重读备注。

    const int accountUid = store->OwnerUid();
    mgr->ClearSession();
    QVERIFY(store->Open(accountUid));
    mgr->RestoreFromCache();
    QCOMPARE(mgr->FriendCount(), 2);
    QCOMPARE(mgr->GetFriendById(firstUid)->_tags, QStringList{firstTag});
    QCOMPARE(mgr->GetFriendById(secondUid)->_tags, QStringList{secondTag});
    QCOMPARE(mgr->GetFriendById(firstUid)->_back, first->_back);
    QCOMPARE(mgr->GetFriendById(secondUid)->_back, second->_back);

    mgr->RemoveFriend(firstUid);
    first->_back.clear();
    first->_tags.clear();
    emit tcp->sig_auth_rsp(first);
    QCOMPARE(mgr->FriendCount(), 2);
    QCOMPARE(mgr->AllTags(), QStringList{secondTag}); //重加时按新关系清掉已删好友的旧标签。
}

void LocalStoreTest::friendPagesKeepLiveChanges()
{
    auto mgr = UserMgr::GetInstance();
    constexpr int editedUid = 22;
    constexpr int removedUid = 23;
    constexpr int addedUid = 24;
    const QJsonObject oldFriend{{"uid", editedUid}, {"name", "Alice"},
        {"back", "old"}, {"tags", QJsonArray{"old"}}};
    const QJsonObject deletedFriend{{"uid", removedUid}, {"name", "Bob"}};
    mgr->AppendFriendList({oldFriend, deletedFriend});

    mgr->BeginFriendSync();
    QVERIFY(mgr->UpdateFriendRelation(editedUid, "new", {"work"}));
    mgr->RemoveFriend(removedUid);
    AuthRsp approval(addedUid, "Carol", "", "", 0, 56);
    approval._tags = {"team"};
    mgr->AddFriend(approval);

    //旧会话页也可能在关系建立之后才到，不能把新好友标成陌生人。
    mgr->AppendChatThreads({QJsonObject{{"thread_id", 56}, {"uid", addedUid},
        {"name", "Carol"}, {"is_friend", false}}});
    mgr->AppendFriendList({oldFriend, deletedFriend});

    QCOMPARE(mgr->FriendCount(), 2);
    QVERIFY(!mgr->CheckFriendById(removedUid));
    QVERIFY(mgr->CheckFriendById(addedUid));
    QCOMPARE(mgr->GetFriendById(editedUid)->_back, QStringLiteral("new"));
    const QStringList tags{"team", "work"};
    QCOMPARE(mgr->AllTags(), tags);

    //后续独立同步仍以服务端为准，不能一直跳过上一轮的 UID。
    mgr->BeginFriendSync();
    mgr->AppendFriendList({oldFriend});
    QCOMPARE(mgr->FriendCount(), 1);
    QCOMPARE(mgr->AllTags(), QStringList{"old"});
}

void LocalStoreTest::friendRemarkIgnoresEarlierReply()
{
    auto mgr = UserMgr::GetInstance();
    auto service = ProfileService::GetInstance();
    auto tcp = TcpMgr::GetInstance();
    constexpr int earlierUid = 22;
    constexpr int currentUid = 23;
    mgr->AppendFriendList({QJsonObject{{"uid", earlierUid}, {"name", "Alice"}},
        QJsonObject{{"uid", currentUid}, {"name", "Bob"}}});
    QSignalSpy results(service.get(), &ProfileService::remarkUpdated);

    QVERIFY(service->updateFriendRelation(currentUid, "new", {"team"}));
    emit tcp->sig_friend_remark_updated({{"error", 0}, {"touid", earlierUid},
        {"remark", "earlier"}, {"tags", QJsonArray{"team"}}});
    emit tcp->sig_friend_remark_updated({{"error", 0}, {"touid", currentUid},
        {"remark", "earlier"}, {"tags", QJsonArray{"team"}}});
    QCOMPARE(results.size(), 0);
    QVERIFY(mgr->GetFriendById(earlierUid)->_back.isEmpty());
    QVERIFY(mgr->GetFriendById(currentUid)->_back.isEmpty());

    emit tcp->sig_friend_remark_updated({{"error", 0}, {"touid", currentUid},
        {"remark", "new"}, {"tags", QJsonArray{"team"}}});
    QCOMPARE(results.size(), 1);
    QCOMPARE(mgr->GetFriendById(currentUid)->_back, QStringLiteral("new"));
    QVERIFY(service->updateFriendRelation(currentUid, "rejected", {}));
    emit tcp->sig_friend_remark_updated({{"error", ErrorCodes::UidInvalid}});
    QCOMPARE(results.size(), 2);
    QVERIFY(!results.last().at(0).toBool());
    QCOMPARE(results.last().at(1).toInt(), currentUid); //失败回包也能结束当前好友的编辑。
}

void LocalStoreTest::groupSnapshotRefreshesInfoAndSavesLocalFlags()
{
    auto mgr = UserMgr::GetInstance();
    constexpr qint64 thread = 52;
    mgr->UpsertGroupThread({{"thread_id", thread}, {"group_name", "Team"},
        {"my_role", 0}, {"unread", 2}});
    QSignalSpy infoChanged(mgr.get(), &UserMgr::GroupInfoChanged);

    //没有消息的群也要有会话行。只补资料时保留未读，并通知资料页更新名字和开关。
    mgr->SetThreadPinned(thread, true);
    mgr->SetThreadVisibility(thread, ThreadVisibility::Hidden);
    mgr->UpsertGroupThread({{"thread_id", thread}, {"group_name", "New Team"}, {"muted", true}});
    QCOMPARE(infoChanged.size(), 1);
    QCOMPARE(mgr->ThreadUnread(thread), 2);
    const auto threads = store->LoadThreads();
    QCOMPARE(threads.size(), 1);
    QCOMPARE(threads.first().thread_id, thread);
    QVERIFY(threads.first().pinned);
    QCOMPARE(threads.first().visibility, ThreadVisibility::Hidden);

    const int accountUid = store->OwnerUid();
    mgr->ClearSession();
    QVERIFY(store->Open(accountUid));
    mgr->RestoreFromCache();
    QVERIFY(mgr->ThreadMuted(thread));
    QCOMPARE(mgr->ThreadTitle(thread), QStringLiteral("New Team"));
    QCOMPARE(mgr->ThreadData(thread)->_visibility, ThreadVisibility::Hidden);
}

void LocalStoreTest::hiddenConversationStaysSearchableAfterRestart()
{
    auto mgr = UserMgr::GetInstance();
    constexpr qint64 threadId = 51;
    constexpr int peerUid = 22;
    const QJsonObject snapshot{{"uid", peerUid}, {"name", "Alice"}, {"is_friend", true},
        {"thread_id", threadId}, {"thread_type", 1}, {"unread", 1}};
    const auto text = QStringLiteral("keep this message");
    const auto draft = QStringLiteral("keep this draft");
    mgr->AppendChatThreads(QJsonArray{snapshot});
    QVERIFY(store->SaveMessages(threadId, 1, peerUid, {message(41, peerUid, text)}, 41));
    store->SaveThreadDraft(threadId, draft);

    ConversationModel source;
    ConversationFilterModel filter;
    filter.setSource(&source);
    QCOMPARE(filter.count(), 1);
    mgr->SetThreadVisibility(threadId, ThreadVisibility::Hidden);
    QCOMPARE(source.activeCount(), 0);
    QCOMPARE(filter.count(), 0);
    QCOMPARE(mgr->UnreadBadgeTotal(), 0);
    QCOMPARE(mgr->ThreadUnread(threadId), 1);

    const int accountUid = store->OwnerUid();
    mgr->ClearSession();
    QVERIFY(store->Open(accountUid));
    mgr->RestoreFromCache();
    mgr->AppendChatThreads(QJsonArray{snapshot}); //相同的登录快照不能使隐藏状态失效。
    QCOMPARE(filter.count(), 0);
    QVERIFY(mgr->CheckFriendById(peerUid));
    const auto history = store->LoadNewest(threadId, 10, nullptr);
    QCOMPARE(history.size(), 1);
    QCOMPARE(history.first().content, text);
    QCOMPARE(store->LoadDraft(threadId), draft);
    QCOMPARE(store->SyncCursor(threadId), 41);
    filter.setFilterText(QStringLiteral(" alice "));
    QCOMPARE(filter.count(), 1);
    QVERIFY(filter.index(0, 0).data(ConversationModel::HiddenRole).toBool());

    mgr->MarkThreadUnread(threadId);
    QVERIFY(filter.index(0, 0).data(ConversationModel::HiddenRole).toBool());
    QCOMPARE(mgr->UnreadBadgeTotal(), 0);
    mgr->IncThreadUnread(threadId, 42);
    filter.setFilterText({});
    QCOMPARE(filter.count(), 1);
    QCOMPARE(mgr->UnreadBadgeTotal(), 2);
    mgr->SetThreadVisibility(threadId, ThreadVisibility::Removed);
    mgr->ClearThreadHistory(threadId);
    filter.setFilterText(QStringLiteral("Alice"));
    QCOMPARE(filter.count(), 0);
    QVERIFY(store->LoadNewest(threadId, 10, nullptr).isEmpty());
    QCOMPARE(store->LoadThreads().first().visibility, ThreadVisibility::Removed);
    mgr->ClearSession();
}

void LocalStoreTest::hiddenConversationReturnsForMessagesReceivedWhileAway()
{
    auto mgr = UserMgr::GetInstance();
    constexpr qint64 threadId = 51;
    constexpr int peerUid = 22;
    const QJsonObject snapshot{{"uid", peerUid}, {"name", "Alice"}, {"is_friend", true},
        {"thread_id", threadId}, {"thread_type", 1}, {"unread", 1}, {"message_id", 40}};
    mgr->AppendChatThreads(QJsonArray{snapshot});
    //隐藏时，登录快照中的最新消息先于历史正文到达。
    mgr->SetThreadVisibility(threadId, ThreadVisibility::Hidden);
    const int accountUid = store->OwnerUid();
    mgr->ClearSession();
    QVERIFY(store->Open(accountUid));
    mgr->RestoreFromCache();

    ConversationModel source;
    ConversationFilterModel filter;
    filter.setSource(&source);
    ConversationRef conv;
    conv._kind = ThreadType::Private;
    conv._thread_id = threadId;
    conv._peer_uid = peerUid;
    const auto received = [=](qint64 id) {
        return std::make_shared<TextChatData>(QString::number(id), QStringLiteral("test"),
            peerUid, accountUid, id, threadId, ChatMessageStatus::Unread);
    };
    QVERIFY(mgr->AppendChatMsgs(conv, {received(40)}, 40));
    QCOMPARE(filter.count(), 0); //隐藏前已知消息的补页不恢复列表。

    auto refreshed = snapshot;
    refreshed["message_id"] = 41;
    refreshed["unread"] = 2;
    mgr->AppendChatThreads(QJsonArray{refreshed});
    QVERIFY(mgr->AppendChatMsgs(conv, {received(41)}, 41));
    QCOMPARE(filter.count(), 1); //断线期间收到的新消息也要恢复会话。
    QCOMPARE(mgr->UnreadBadgeTotal(), 2);

    mgr->SetThreadVisibility(threadId, ThreadVisibility::Hidden);
    auto attachment = received(42);
    attachment->_msg_type = ChatMsgType::File;
    attachment->_resource_ready = false;
    QVERIFY(mgr->AppendChatMsgs(conv, {attachment}, 42));
    QCOMPARE(filter.count(), 0); //附件正文先到，上传完成后才算送达。

    auto recalled = received(43);
    recalled->_recalled = true;
    QVERIFY(mgr->AppendChatMsgs(conv, {received(41), recalled}, 2, true));
    QCOMPARE(filter.count(), 0); //旧消息和新撤回记录都不恢复会话。

    auto ready = std::make_shared<TextChatData>(*attachment);
    ready->_resource_ready = true;
    QVERIFY(mgr->AppendChatMsgs(conv, {ready}, 3, true));
    QCOMPARE(filter.count(), 1); //附件就绪只推进变更游标，也能恢复会话。
    mgr->ClearSession();
}

void LocalStoreTest::muteStateFollowsLocalSettingsAndGroupReplies()
{
    auto mgr = UserMgr::GetInstance();
    auto service = GroupService::GetInstance();
    auto tcp = TcpMgr::GetInstance();
    constexpr qint64 privateId = 51;
    constexpr qint64 groupId = 52;
    mgr->AppendChatThreads({
        QJsonObject{{"thread_id", privateId}, {"thread_type", 1}, {"uid", 22},
            {"name", "Alice"}, {"is_friend", true}, {"unread", 2}},
        QJsonObject{{"thread_id", groupId}, {"thread_type", 2}, {"group_name", "Team"},
            {"my_role", 0}, {"muted", false}, {"unread", 3}},
    });

    ConversationModel model;
    QSignalSpy resets(&model, &ConversationModel::modelReset);
    const auto muted = [&model](qint64 threadId) {
        return model.index(model.indexOfThread(threadId), 0).data(ConversationModel::MutedRole).toBool();
    };
    QCOMPARE(mgr->UnreadBadgeTotal(), 5);
    mgr->SetThreadMuted(privateId, true);
    QVERIFY(muted(privateId));
    QCOMPARE(mgr->UnreadBadgeTotal(), 3);

    QSignalSpy sends(tcp.get(), &TcpMgr::sig_send_data);
    service->SetMuted(groupId, true);
    service->SetMuted(groupId, true); //同时从菜单和资料操作只发一次。
    QCOMPARE(sends.size(), 1);
    const auto frame = QJsonDocument::fromJson(sends.first().at(1).toByteArray()).object();
    QCOMPARE(frame.value("thread_id").toInteger(), groupId);
    QCOMPARE(frame.value("action").toString(), QStringLiteral("mute"));
    QCOMPARE(frame.value("value").toString(), QStringLiteral("1"));
    QVERIFY(service->IsMutePending(groupId));
    QVERIFY(!muted(groupId));

    const auto requestOn = frame.value("request_id").toInteger();
    const QJsonObject firstReply{{"thread_id", groupId}, {"action", "mute"}, {"request_id", requestOn},
        {"error", 0}, {"value", "1"}};
    tcp->sig_group_updated(firstReply);
    QVERIFY(!service->IsMutePending(groupId));
    QVERIFY(muted(groupId));
    QCOMPARE(mgr->UnreadBadgeTotal(), 0);
    QCOMPARE(resets.size(), 0); //免打扰只刷新相关状态，保留列表位置。

    service->SetMuted(groupId, false);
    const auto secondFrame = QJsonDocument::fromJson(sends.last().at(1).toByteArray()).object();
    tcp->sig_group_updated(firstReply); //旧回包不能结束后来提交的修改。
    QVERIFY(service->IsMutePending(groupId));
    QVERIFY(muted(groupId));
    const auto requestOff = secondFrame.value("request_id").toInteger();
    QVERIFY(requestOn > 0 && requestOff > requestOn);
    tcp->sig_group_updated({{"thread_id", groupId}, {"action", "mute"}, {"request_id", requestOff},
        {"error", 1}, {"value", "0"}});
    QVERIFY(!service->IsMutePending(groupId));
    QVERIFY(muted(groupId)); //失败继续显示上次成功保存的设置。

    const int accountUid = store->OwnerUid();
    mgr->ClearSession();
    QVERIFY(store->Open(accountUid));
    mgr->RestoreFromCache();
    QVERIFY(mgr->ThreadMuted(privateId));
    QVERIFY(mgr->ThreadMuted(groupId));
    mgr->ClearSession();
}

QTEST_GUILESS_MAIN(LocalStoreTest)
#include "local_store_test.moc"
