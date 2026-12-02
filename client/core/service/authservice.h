#ifndef AUTHSERVICE_H
#define AUTHSERVICE_H

#include "core/singleton.h"
#include "network/types.h"

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVariant>
#include <QVariantList>

//账号鉴权服务：验证码 / 注册 / 重置密码 / 登录
//只负责协议：构造请求、解析响应、把结果翻译成界面能直接展示的文案。
//不持有任何界面状态，调用方通过信号拿到结果。

class AuthService : public QObject, public Singleton<AuthService>
{
    Q_OBJECT

public:
    friend class Singleton<AuthService>;
    ~AuthService(); //断开网关回包与认证页之间的转发。

    //向网关校验邮箱和密码。成功时交出聊天端点及令牌，长连接另行建立。
    void login(const QString &email, const QString &password);
    //module 决定验证码走注册还是重置流程（两者的回包信号不同）
    void sendVerifyCode(const QString &email, Modules module);
    //提交验证码与两次密码。是否创建成功以网关回包为准。
    void registerUser(const QString &user, const QString &email, const QString &password,
        const QString &confirm, const QString &code);
    //验证邮箱、用户名和验证码后提交新密码。
    void resetPassword(
        const QString &user, const QString &email, const QString &password, const QString &code);

    //用已有令牌重新向网关获取聊天路由，重连时可换到可用实例。
    void resumeChat(const ServerInfo &info);
    //用当前令牌和登录密码确认注销，结果可能附带尚未处理的群。
    void closeAccount(int uid, const QString &token, const QString &password);

signals:
    //向会话层报告选路结果，error 为服务端错误或通讯错误。
    void routeResumed(const QJsonObject &route, int error);
    //注销结果。名下仍有群时，groups 供界面逐个跳转处理。
    void accountClosureFinished(int uid, int error, const QVariantList &groups);
    //网关已完成认证，将端点和令牌交给登录页。
    void loginSucceeded(const ServerInfo &info, const QString &email);
    //密码校验或网关请求失败，message 是界面可直接展示的原因。
    void loginFailed(const QString &message);

    //module 标识发码的来源，只有发起请求的页面启动倒计时。
    void verifyCodeSent(const QString &email, Modules module);
    //请求验证码失败，页面恢复发码操作。
    void verifyCodeFailed(const QString &message, Modules module);

    //注册成功后把邮箱和 UID 交给页面，用户可继续登录。
    void registered(const QString &email, int uid);
    void registerFailed(const QString &message); //注册失败后保留表单值，由页面显示错误。

    void passwordReset(const QString &email); //返回被更新的邮箱，回登录页时可用它预填。
    void resetFailed(const QString &message); //改密失败，页面可以继续核对字段或重试。

private:
    AuthService(); //订阅 HttpMgr 的认证回包，并按请求编号拆到具体流程。
    //接收密码登录响应，不处理与登录模块无关的请求。
    void onLoginResponse(HttpRequest id, QString res, TransportError err);
    //处理注册页的发码或提交结果。
    void onRegResponse(HttpRequest id, QString res, TransportError err);
    //区分改密页的验证码回包和改密回包。
    void onResetResponse(HttpRequest id, QString res, TransportError err);
};

#endif // AUTHSERVICE_H
