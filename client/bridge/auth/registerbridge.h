#ifndef REGISTERBRIDGE_H
#define REGISTERBRIDGE_H

#include "bridge/app/pagebridge.h"

#include <QObject>
#include <QString>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

//注册页桥接对象
//校验规则与接口调用都在这里，QML 只负责布局与绑定。
class RegisterBridge : public PageBridge
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString user READ user WRITE setUser NOTIFY userChanged)
    Q_PROPERTY(QString email READ email WRITE setEmail NOTIFY emailChanged)
    Q_PROPERTY(QString code READ code WRITE setCode NOTIFY codeChanged)
    Q_PROPERTY(QString password READ password WRITE setPassword NOTIFY passwordChanged)
    Q_PROPERTY(QString confirm READ confirm WRITE setConfirm NOTIFY confirmChanged)
    Q_PROPERTY(bool codeBusy READ codeBusy NOTIFY codeBusyChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString tipText READ tipText NOTIFY tipTextChanged)
    Q_PROPERTY(bool tipOk READ tipOk NOTIFY tipOkChanged)
    Q_PROPERTY(bool done READ done NOTIFY doneChanged)
    Q_PROPERTY(int countdown READ countdown NOTIFY countdownChanged)

public:
    explicit RegisterBridge(QObject *parent = nullptr);

    QString user() const { return _user; }
    void setUser(const QString &value);
    QString email() const { return _email; }
    void setEmail(const QString &value);
    QString code() const { return _code; }
    void setCode(const QString &value);
    QString password() const { return _password; }
    void setPassword(const QString &value);
    QString confirm() const { return _confirm; }
    void setConfirm(const QString &value);

    bool codeBusy() const { return _codeBusy; }
    bool busy() const { return _busy; }
    QString tipText() const { return _tipText; }
    bool tipOk() const { return _tipOk; }
    bool done() const { return _done; }
    int countdown() const { return _countdown; }

    Q_INVOKABLE void sendCode();
    Q_INVOKABLE void submit();

signals:
    void userChanged();
    void emailChanged();
    void codeChanged();
    void passwordChanged();
    void confirmChanged();
    void busyChanged();
    void codeBusyChanged();
    void tipTextChanged();
    void tipOkChanged();
    void doneChanged();
    void countdownChanged();

private:
    //验证码发送或表单保存期间不接受离开当前认证页的操作。
    bool navigationBlocked() const override { return _busy || _codeBusy; }
    bool checkEmail();
    bool checkPassword();
    void setTip(const QString &text, bool ok);
    void setBusy(bool busy);

    QString _user; //准备注册的用户名。
    QString _email; //发验证码与创建账号共用的邮箱。
    QString _code; //用户输入的验证码。
    QString _password; //提交前只在当前表单暂存的密码。
    QString _confirm; //第二次输入，交由注册流程核对。
    QString _tipText; //表单下方最近一次结果或校验提示。
    bool _tipOk = false; //决定提示使用成功色还是错误色。
    bool _busy = false; //正在提交创建账号请求。
    bool _codeBusy = false; //请求验证码尚未返回。
    bool _done = false; //账号已创建，定时返回登录页。
    int _countdown = 0; //还要等待多少秒才能重发验证码。
    QTimer _countdownTimer; //每秒刷新发码按钮上的倒计时。
};

#endif // REGISTERBRIDGE_H
