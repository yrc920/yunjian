#ifndef RESETBRIDGE_H
#define RESETBRIDGE_H

#include "bridge/app/pagebridge.h"

#include <QObject>
#include <QString>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

//重置密码页桥接对象
class ResetBridge : public PageBridge
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString user READ user WRITE setUser NOTIFY userChanged)
    Q_PROPERTY(QString email READ email WRITE setEmail NOTIFY emailChanged)
    Q_PROPERTY(QString code READ code WRITE setCode NOTIFY codeChanged)
    Q_PROPERTY(QString password READ password WRITE setPassword NOTIFY passwordChanged)
    Q_PROPERTY(bool codeBusy READ codeBusy NOTIFY codeBusyChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString tipText READ tipText NOTIFY tipTextChanged)
    Q_PROPERTY(bool tipOk READ tipOk NOTIFY tipOkChanged)
    Q_PROPERTY(bool done READ done NOTIFY doneChanged)
    Q_PROPERTY(int countdown READ countdown NOTIFY countdownChanged)

public:
    explicit ResetBridge(QObject *parent = nullptr);

    QString user() const { return _user; }
    void setUser(const QString &value);
    QString email() const { return _email; }
    void setEmail(const QString &value);
    QString code() const { return _code; }
    void setCode(const QString &value);
    QString password() const { return _password; }
    void setPassword(const QString &value);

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
    void setTip(const QString &text, bool ok);
    void setBusy(bool busy);

    QString _user; //与邮箱绑定的用户名，用于改密校验。
    QString _email; //接收验证码的邮箱。
    QString _code; //用户从邮件中填入的验证码。
    QString _password; //准备提交的新密码。
    QString _tipText; //发码、字段校验或改密结果。
    bool _tipOk = false; //提示是否使用成功状态。
    bool _busy = false; //改密请求正在等待网关回包。
    bool _codeBusy = false; //发码请求尚未返回。
    bool _done = false; //密码已更新，页面准备返回登录。
    int _countdown = 0; //下次能重新发码前的秒数。
    QTimer _countdownTimer; //按秒更新等待时间，页面据此打开重发入口。
};

#endif // RESETBRIDGE_H
