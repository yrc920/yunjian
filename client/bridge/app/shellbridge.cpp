#include "shellbridge.h"

#include "core/service/authservice.h"
#include "core/service/sessionservice.h"
#include "core/state/usermgr.h"
#include "core/store/autologinstore.h"
#include "core/store/cachekey.h"
#include "network/tcpmgr.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QGuiApplication>
#include <QObject>
#include <QSet>
#include <QString>
#include <QVariant>

//应用外壳只处理登录、聊天和中断提示。聊天内部的页面切换由工作区负责。

namespace {

ShellBridge *g_shell = nullptr;

const QString kLogin = QStringLiteral("login");
const QString kChat = QStringLiteral("chat");

} // namespace

ShellBridge::ShellBridge(QObject *parent) : QObject(parent)
{
    g_shell = this;

    auto *tcp = TcpMgr::GetInstance().get();
    connect(
        SessionService::GetInstance().get(), &SessionService::sessionReady, this,
        [this] {
            if (!SessionService::GetInstance()->isReady())
                return;
            setReconnecting(false);
            go(kChat);
        },
        Qt::QueuedConnection); //登录页先处理会话就绪并保存令牌，再卸载
    connect(SessionService::GetInstance().get(), &SessionService::reconnecting, this,
        [this](int attempt) {
            setReconnecting(true, tr("连接已断开，正在重连…（第 %1 次）").arg(attempt));
        });
    connect(SessionService::GetInstance().get(), &SessionService::reconnected, this,
        [this] { setReconnecting(false); });
    connect(SessionService::GetInstance().get(), &SessionService::reconnectFailed, this,
        [this](const QString &message) {
            setReconnecting(false);
            showOfflineNotice(message);
        });
    //新消息通知：已经在这条会话里看的时候不打扰；页面不在聊天页也不弹
    connect(SessionService::GetInstance().get(), &SessionService::messageArrived, this,
        [this](const QString &title, const QString &body, qint64 threadId, int threadType,
            int peerUid) {
            if (_page != kChat || threadId <= 0)
                return;
            if (UserMgr::GetInstance()->ActiveThread() == threadId)
                return;
            //免打扰的会话不弹系统通知，会话行与角标仍然自己更新
            if (UserMgr::GetInstance()->ThreadMuted(threadId))
                return;
            emit messageArrived(title, body, threadId, threadType, peerUid);
        });
    //Dock/任务栏角标跟着未读总数走；免打扰会话已经在 UnreadBadgeTotal 里跳过
    auto *userMgr = UserMgr::GetInstance().get();
    //刷新会话行和左栏的未读角标。
    connect(userMgr, &UserMgr::UnreadChanged, this, [this, userMgr] {
        if (auto *app = qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
            app->setBadgeNumber(userMgr->UnreadBadgeTotal());
        emit unreadTotalChanged();
    });
    connect(userMgr, &UserMgr::SessionCleared, this, [this] {
        if (auto *app = qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
            app->setBadgeNumber(0);
        emit unreadTotalChanged();
    });
    connect(AuthService::GetInstance().get(), &AuthService::accountClosureFinished, this,
        [this](int uid, int error, const QVariantList &) {
            if (error == 0)
                finishAccountClosure(uid);
        });
    connect(tcp, &TcpMgr::sig_notify_offline, this, [this](int reason) {
        if (reason == 4) {
            finishAccountClosure(UserMgr::GetInstance()->GetUid());
            return;
        }
        //被顶号时只提示、不自动重连：旧凭证再登录会把新会话顶回去，形成互踢
        setReconnecting(false);
        QString text;
        switch (reason) {
        case 2:
            AutoLoginStore::Clear();
            text = tr("登录凭证已失效，请重新输入密码。");
            break;
        case 3:
            text = tr("服务端已断开该连接，请稍后重试。");
            break;
        case 5:
            AutoLoginStore::Clear();
            text = tr("账号已暂停使用，请联系管理员。");
            break;
        default:
            text = tr("同账号异地登录，该终端已下线。");
            break;
        }
        showOfflineNotice(text);
        SessionService::GetInstance()->closeSession();
    });
    //普通断线不再直接弹"连接中断"：SessionService 会先自动重连，
    //连续失败或凭证失效时才通过 reconnectFailed 进入弹层
}

ShellBridge::~ShellBridge()
{
    //只清除指向自身的全局访问入口。
    if (g_shell == this)
        g_shell = nullptr;
}

ShellBridge *ShellBridge::instance()
{
    return g_shell; //取当前有效的应用外壳，退出过程中可能没有对象。
}

int ShellBridge::unreadTotal() const
{
    return UserMgr::GetInstance()->UnreadBadgeTotal();
}

//切页；未知目标回落到登录页，避免把窗口留空
void ShellBridge::go(const QString &target)
{
    static const QSet<QString> known = {
        kLogin, QStringLiteral("register"), QStringLiteral("reset"), kChat};

    const QString next = known.contains(target) ? target : kLogin;
    if (_page == next)
        return;

    //离开聊天页就不再显示重连横条
    if (next == kLogin)
        setReconnecting(false);
    _page = next;
    emit pageChanged();
}

void ShellBridge::setReconnecting(bool active, const QString &text)
{
    const QString next = active ? text : QString();
    if (_reconnecting == active && _reconnectText == next)
        return;
    _reconnecting = active;
    _reconnectText = next;
    emit reconnectingChanged();
}

//只有停在聊天页时才提示掉线，同一时间只提示一次
void ShellBridge::showOfflineNotice(const QString &message)
{
    //登录页本来就没建立会话，不必打扰；已经提示过的不重复弹
    if (_page != kChat || !_notice.isEmpty())
        return;

    _notice = message;
    emit noticeChanged();
}

//主动退出：与掉线不同的是不会弹提示，直接回登录页。
//先切页再关连接，避免 closeSession 触发的断线信号被当成异常提示
void ShellBridge::logout()
{
    _notice.clear(); //清空窗口中断提示。
    emit noticeChanged();
    setReconnecting(false);
    AutoLoginStore::Clear(); //用户主动退出：连同自动登录凭据一起清掉，下次回到登录页
    go(kLogin);
    //明确退出要通知服务端吊销令牌；closeSession 只负责最终断开
    SessionService::GetInstance()->logout();
    UserMgr::GetInstance()->ClearSession();
}

//关提示、回登录页、结束会话
void ShellBridge::dismissNotice()
{
    _notice.clear(); //清空窗口中断提示。
    emit noticeChanged();
    setReconnecting(false);

    //先离开聊天页：关连接会再发一次 sig_connection_closed，此时已不在聊天页，不会重复提示
    go(kLogin);
    SessionService::GetInstance()->closeSession();
}

void ShellBridge::finishAccountClosure(int uid)
{
    auto *manager = UserMgr::GetInstance().get();
    if (uid <= 0 || manager->GetUid() != uid)
        return;

    const QString accountDir = UserMgr::AccountRootPath();
    AutoLoginStore::Clear();
    _notice.clear(); //清空窗口中断提示。
    emit noticeChanged();
    emit accountClosed();
    go(kLogin);
    SessionService::GetInstance()->closeSession();
    manager->ClearSession();
#ifdef Q_OS_MACOS
    if (!accountDir.isEmpty() && !RemoveMacCacheKeys(accountDir))
        qWarning() << "Could not clear the protected cache keys for uid" << uid;
#endif
    if (!accountDir.isEmpty() && !QDir(accountDir).removeRecursively())
        qWarning() << "Could not clear closed account data for uid" << uid;
}
