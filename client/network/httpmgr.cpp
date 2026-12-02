#include "httpmgr.h"

#include "core/log.h"
#include "network/types.h"

#include <QByteArray>
#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QObject>
#include <QString>
#include <QUrl>

//HTTP 请求的回包先分通讯结果与业务正文，然后按发起模块通知认证服务。

HttpMgr::HttpMgr()
{
    //将http请求完成的信号连接到对应的槽函数,槽函数再根据模块分发到对应的模块处理(解耦合)
    connect(this, &HttpMgr::sig_http_finish, this, &HttpMgr::slot_http_finished);
}

HttpMgr::~HttpMgr()
{
}

void HttpMgr::PostHttpReq(QUrl url, QJsonObject json, HttpRequest req_id, Modules mod)
{
    const QByteArray data = QJsonDocument(json).toJson();
    QNetworkRequest request(url);
    request.setTransferTimeout(12000);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setHeader(QNetworkRequest::ContentLengthHeader, QByteArray::number(data.length()));

    auto self = shared_from_this(); //收到回包前保持 HttpMgr 存活
    QNetworkReply *reply = _manager.post(request, data);
    QObject::connect(reply, &QNetworkReply::finished, [self, reply, req_id, mod]() {
        if (reply->error() != QNetworkReply::NoError) {
            qCDebug(lcNet) << reply->errorString();
            emit self->sig_http_finish(req_id, "", TransportError::Network, mod);
        } else {
            const QString res = reply->readAll();
            emit self->sig_http_finish(req_id, res, TransportError::Success, mod);
        }
        reply->deleteLater(); //等 finished 回调退出后再销毁
    });
}

void HttpMgr::slot_http_finished(HttpRequest id, QString res, TransportError err, Modules mod)
{
    //按请求发起的认证页面分派，不让每个页面接收其他模块的回包。
    switch (mod) {
    case Modules::REGISTERMOD:
        emit sig_reg_mod_finish(id, res, err);
        break;
    case Modules::RESETMOD:
        emit sig_reset_mod_finish(id, res, err);
        break;
    case Modules::LOGINMOD:
        emit sig_login_mod_finish(id, res, err);
        break;
    }
}
