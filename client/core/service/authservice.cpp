#include "authservice.h"

#include "core/log.h"
#include "network/types.h"
#include "network/httpmgr.h"
#include "protocol/Protocol.h"

#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QString>
#include <QUrl>

//把网关的 JSON 和传输结果转成可供页面处理的认证信号。密码格式由认证请求共享。

namespace {
//网关沿用长度异或后的密码做哈希，三条认证路径必须使用相同表示。
QString encodePassword(QString password)
{
    const auto length = password.size() % 255;
    for (qsizetype i = 0; i < length; ++i)
        password[i] = QChar(static_cast<ushort>(password.at(i).unicode() ^ length));
    return password;
}

enum class Flow { Login, Register, Reset };

QString codeText(int code, Flow flow)
{
    switch (code) {
    case ErrorCodes::Error_Json:
        return QStringLiteral("请求数据不完整，请重试");
    case ErrorCodes::RPCFailed:
        return QStringLiteral("服务器繁忙，请稍后再试");
    case ErrorCodes::VerifyExpired:
        return QStringLiteral("验证码已过期，请重新获取");
    case ErrorCodes::VerifyCodeErr:
        return QStringLiteral("验证码不正确");
    case ErrorCodes::UserExist:
        return QStringLiteral("该邮箱或用户名已被注册");
    case ErrorCodes::PasswdErr:
        //注册流程里表示「两次输入的密码不一致」
        return flow == Flow::Register ? QStringLiteral("两次输入的密码不一致")
                                      : QStringLiteral("密码不正确");
    case ErrorCodes::EmailNotMatch:
        return QStringLiteral("用户名与邮箱不匹配");
    case ErrorCodes::PasswdUpFailed:
        return QStringLiteral("密码更新失败，请稍后再试");
    case ErrorCodes::PasswdInvalid:
        return QStringLiteral("邮箱或密码不正确");
    case ErrorCodes::AccountSuspended:
        return QStringLiteral("账号已暂停使用，请联系管理员");
    case ErrorCodes::VerifyTooFrequent:
        return QStringLiteral("验证码发送过于频繁，请稍后再试");
    case ErrorCodes::VerifySendFailed:
        return QStringLiteral("验证码邮件发送失败，请稍后再试");
    case ErrorCodes::ServiceUnavailable:
        return QStringLiteral("登录服务暂时不可用，请稍后重试");
    case ErrorCodes::TooManyRequests:
        return QStringLiteral("操作过于频繁，请稍后再试");
    default:
        break;
    }
    return QStringLiteral("操作失败（错误码 %1）").arg(code);
}

//解析回包：成功时给出对象，失败时给出可直接展示的文案
bool parse(const QString &res, Flow flow, QJsonObject *obj, QString *message)
{
    const QJsonDocument doc = QJsonDocument::fromJson(res.toUtf8());
    if (doc.isNull() || !doc.isObject()) {
        *message = QStringLiteral("服务器返回的数据无法解析");
        return false;
    }
    *obj = doc.object();
    const int code = obj->value(QStringLiteral("error")).toInt(-1);
    if (code != 0) {
        *message = codeText(code, flow);
        return false;
    }
    return true;
}

} // namespace

AuthService::AuthService()
{
    auto *http = HttpMgr::GetInstance().get();
    connect(http, &HttpMgr::sig_login_mod_finish, this, &AuthService::onLoginResponse);
    connect(http, &HttpMgr::sig_reg_mod_finish, this, &AuthService::onRegResponse);
    connect(http, &HttpMgr::sig_reset_mod_finish, this, &AuthService::onResetResponse);
    connect(http, &HttpMgr::sig_http_finish, this,
        [this](HttpRequest id, const QString &body, TransportError transport, Modules) {
            if (id != HttpRequest::ID_CLOSE_ACCOUNT && id != HttpRequest::ID_RESUME_CHAT)
                return;
            const auto response = QJsonDocument::fromJson(body.toUtf8()).object();
            if (id == HttpRequest::ID_RESUME_CHAT) {
                emit routeResumed(response,
                    transport == TransportError::Success ? response.value("error").toInt(-1) : -1);
                return;
            }
            emit accountClosureFinished(response.value("uid").toInt(),
                transport == TransportError::Success ? response.value("error").toInt(-1) : -1,
                response.value("groups").toArray().toVariantList());
        });
}

AuthService::~AuthService()
{
}

//发起登录：密码按协议做 XOR 变形，成功后从回包取 uid / host / port / token
void AuthService::login(const QString &email, const QString &password)
{
    QJsonObject body;
    body["email"] = email;
    body["passwd"] = encodePassword(password); //与网关约定：密码做可逆变形后再发送

    //正式提交网关请求，结果从对应模块的信号返回。
    HttpMgr::GetInstance()->PostHttpReq(
        QUrl(gate_url_prefix + "/user_login"), body, HttpRequest::ID_LOGIN_USER, Modules::LOGINMOD);
}

//请求验证码；module 区分注册与重置，两条流程的回包各走各的槽
void AuthService::sendVerifyCode(const QString &email, Modules module)
{
    QJsonObject body;
    body["email"] = email;

    //正式提交网关请求，结果从对应模块的信号返回。
    HttpMgr::GetInstance()->PostHttpReq(
        QUrl(gate_url_prefix + "/get_verifycode"), body, HttpRequest::ID_GET_VERIFY_CODE, module);
}

//提交注册：用户名 + 邮箱 + 密码 + 确认密码 + 验证码
void AuthService::registerUser(const QString &user, const QString &email, const QString &password,
    const QString &confirm, const QString &code)
{
    QJsonObject body;
    body["user"] = user;
    body["email"] = email;
    body["passwd"] = encodePassword(password);
    body["confirm"] = encodePassword(confirm);
    body["verifycode"] = code;

    //正式提交网关请求，结果从对应模块的信号返回。
    HttpMgr::GetInstance()->PostHttpReq(QUrl(gate_url_prefix + "/user_register"), body,
        HttpRequest::ID_REG_USER, Modules::REGISTERMOD);
}

//提交重置密码：用户名 + 邮箱 + 新密码 + 验证码
void AuthService::resetPassword(
    const QString &user, const QString &email, const QString &password, const QString &code)
{
    QJsonObject body;
    body["user"] = user;
    body["email"] = email;
    body["passwd"] = encodePassword(password);
    body["verifycode"] = code;

    //正式提交网关请求，结果从对应模块的信号返回。
    HttpMgr::GetInstance()->PostHttpReq(
        QUrl(gate_url_prefix + "/reset_pwd"), body, HttpRequest::ID_RESET_PWD, Modules::RESETMOD);
}

//登录回包：错误码翻成文案，成功则把服务器信息交给会话层
void AuthService::onLoginResponse(HttpRequest id, QString res, TransportError err)
{
    if (id != HttpRequest::ID_LOGIN_USER)
        return;

    if (err != TransportError::Success) {
        emit loginFailed(QStringLiteral("网络连接失败，请检查服务器地址"));
        return;
    }

    QJsonObject obj;
    QString message;
    if (!parse(res, Flow::Login, &obj, &message)) {
        emit loginFailed(message);
        return;
    }

    ServerInfo info;
    info.Uid = obj["uid"].toInt(); //把收到的用户 UID记入该对象。
    info.Host = obj["host"].toString(); //把收到的服务地址记入该对象。
    info.Port = obj["port"].toString(); //把收到的服务端口记入该对象。
    info.Token = obj["token"].toString(); //把收到的登录令牌记入该对象。
    info.ResHost = obj["res_host"].toString();
    info.ResPort = obj["res_port"].toString();

    qCDebug(lcApp) << "[auth] login ok, uid =" << info.Uid << "host =" << info.Host
                   << "port =" << info.Port << "resource =" << info.ResHost << info.ResPort;

    emit loginSucceeded(info, obj["email"].toString());
}

//注册回包：成功带上 uid，失败给出可展示的文案
void AuthService::onRegResponse(HttpRequest id, QString res, TransportError err)
{
    if (id == HttpRequest::ID_GET_VERIFY_CODE) {
        if (err != TransportError::Success) {
            emit verifyCodeFailed(
                QStringLiteral("网络连接失败，请检查服务器地址"), Modules::REGISTERMOD);
            return;
        }
        QJsonObject obj;
        QString message;
        if (!parse(res, Flow::Register, &obj, &message)) {
            emit verifyCodeFailed(message, Modules::REGISTERMOD);
            return;
        }
        emit verifyCodeSent(obj["email"].toString(), Modules::REGISTERMOD);
        return;
    }

    if (err != TransportError::Success) {
        emit registerFailed(QStringLiteral("网络连接失败，请检查服务器地址"));
        return;
    }
    QJsonObject obj;
    QString message;
    if (!parse(res, Flow::Register, &obj, &message)) {
        emit registerFailed(message);
        return;
    }
    emit registered(obj["email"].toString(), obj["uid"].toInt());
}

//重置密码回包：成功提示改密完成，失败给出原因
void AuthService::onResetResponse(HttpRequest id, QString res, TransportError err)
{
    if (id == HttpRequest::ID_GET_VERIFY_CODE) {
        if (err != TransportError::Success) {
            emit verifyCodeFailed(
                QStringLiteral("网络连接失败，请检查服务器地址"), Modules::RESETMOD);
            return;
        }
        QJsonObject obj;
        QString message;
        if (!parse(res, Flow::Reset, &obj, &message)) {
            emit verifyCodeFailed(message, Modules::RESETMOD);
            return;
        }
        emit verifyCodeSent(obj["email"].toString(), Modules::RESETMOD);
        return;
    }

    if (err != TransportError::Success) {
        emit resetFailed(QStringLiteral("网络连接失败，请检查服务器地址"));
        return;
    }
    QJsonObject obj;
    QString message;
    if (!parse(res, Flow::Reset, &obj, &message)) {
        emit resetFailed(message);
        return;
    }
    emit passwordReset(obj["email"].toString());
}

void AuthService::closeAccount(int uid, const QString &token, const QString &password)
{
    //正式提交网关请求，结果从对应模块的信号返回。
    HttpMgr::GetInstance()->PostHttpReq(QUrl(gate_url_prefix + "/close_account"),
        QJsonObject{{"uid", uid}, {"token", token}, {"passwd", encodePassword(password)}},
        HttpRequest::ID_CLOSE_ACCOUNT, LOGINMOD);
}

void AuthService::resumeChat(const ServerInfo &info)
{
    //正式提交网关请求，结果从对应模块的信号返回。
    HttpMgr::GetInstance()->PostHttpReq(QUrl(gate_url_prefix + "/resume_chat"),
        QJsonObject{{"uid", info.Uid}, {"token", info.Token}}, HttpRequest::ID_RESUME_CHAT,
        LOGINMOD);
}
