#ifndef LOGINBRIDGE_H
#define LOGINBRIDGE_H

#include "bridge/app/pagebridge.h"
#include "network/types.h"

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

//登录页与 C++ 之间的唯一边界
//QML 只声明结构：绑定 email / password 属性，点按钮调 login()。
//校验、请求、错误文案全部在这里，界面不出现任何协议字段。

class LoginBridge : public PageBridge
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString email READ email WRITE setEmail NOTIFY emailChanged)
    Q_PROPERTY(QString password READ password WRITE setPassword NOTIFY passwordChanged)
    Q_PROPERTY(bool passwordVisible READ passwordVisible NOTIFY passwordVisibleChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString busyText READ busyText NOTIFY busyTextChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY errorTextChanged)
    Q_PROPERTY(bool remember READ remember WRITE setRemember NOTIFY rememberChanged)

public:
    explicit LoginBridge(QObject *parent = nullptr);

    QString email() const { return _email; }
    void setEmail(const QString &value);

    QString password() const { return _password; }
    void setPassword(const QString &value);

    bool passwordVisible() const { return _passwordVisible; }
    bool busy() const { return _busy; }
    QString busyText() const { return _busyText; }
    QString errorText() const { return _errorText; }
    bool remember() const { return _remember; }
    void setRemember(bool value);

    Q_INVOKABLE void login(); //提交登录：先做本地校验，再走 HTTP 登录 + 长连接登录
    Q_INVOKABLE void togglePasswordVisible();
    Q_INVOKABLE void clearError(); //用户开始修改表单时，清掉上一轮请求的错误。
    //有可用凭据时直接用令牌恢复会话；返回 false 表示需要手工登录
    Q_INVOKABLE bool tryAutoLogin();

signals:
    void emailChanged();
    void passwordChanged();
    void passwordVisibleChanged();
    void busyChanged();
    void busyTextChanged();
    void errorTextChanged();
    void rememberChanged();
    void autoLoginExpired(); //自动登录失败：凭据已清除，界面应把焦点交给密码框

private:
    bool navigationBlocked() const override { return _busy; }
    bool checkEmail();
    bool checkPassword();
    void setBusy(bool busy);
    void setBusyText(const QString &text);
    void setError(const QString &text);
    void handleConnectFailure(const QString &message, int code);

    QString _email; //登录表单输入的邮箱。
    QString _password; //仅供当前请求使用的密码输入。
    QString _busyText; //告诉用户当前在校验密码，还是在连接聊天服务。
    QString _errorText; //最近一次校验或登录失败的提示。
    bool _passwordVisible = false; //表示密码框是否明文显示，影响显示方式。
    bool _busy = false; //认证或接入聊天服务的请求尚未结束。
    bool _remember = true; //默认记住，用户可在登录页取消
    bool _autoLogin = false; //当前这次忙状态是否由自动登录触发
    bool _waitingAutoRoute = false; //自动登录正在等待网关用令牌重新分配地址。
    ServerInfo _session; //登录成功后待落盘的会话信息
    QString _sessionEmail; //本次登录对应的邮箱，登录完成后才与令牌一起保存。
};

#endif // LOGINBRIDGE_H
