#ifndef HTTPMGR_H
#define HTTPMGR_H

#include "core/singleton.h"
#include "network/types.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QUrl>
//网关 HTTP 请求的入口。认证页按模块接收回包，通讯错误由调用方转成提示。
class HttpMgr : public QObject,
                public Singleton<HttpMgr>,
                public std::enable_shared_from_this<HttpMgr>
{
    Q_OBJECT

public:
    ~HttpMgr(); //释放 Qt 网络管理器及其持有的请求。
    void PostHttpReq(QUrl url, QJsonObject json, HttpRequest req_id, Modules mod); //发送http请求

private:
    friend class Singleton<HttpMgr>; //使基类创建实例时可以访问私有构造函数
    HttpMgr(); //把通用完成信号接到模块分发槽。
    QNetworkAccessManager _manager; //网络访问管理器，用于发送http请求

private slots:
    //http请求完成的槽函数,根据模块分发到对应的模块处理(解耦合)
    void slot_http_finished(HttpRequest id, QString res, TransportError err, Modules mod);

signals:
    //http请求完成的信号
    void sig_http_finish(HttpRequest id, QString res, TransportError err, Modules mod);
    //注册模块http请求完成的信号
    void sig_reg_mod_finish(HttpRequest id, QString res, TransportError err);
    //重置密码模块http请求完成的信号
    void sig_reset_mod_finish(HttpRequest id, QString res, TransportError err);
    //登录模块http请求完成的信号
    void sig_login_mod_finish(HttpRequest id, QString res, TransportError err);
};

#endif // HTTPMGR_H
