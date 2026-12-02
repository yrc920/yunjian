#include "autologinstore.h"

#include <QDateTime>
#include <QSettings>
#include <QString>

//本机只保存恢复会话所需的令牌和时间。路由在恢复时重新向网关取得。

namespace {

//与服务端的令牌有效期保持一致；客户端只做提前拦截，真正的判断仍由服务端做
constexpr qint64 kTokenLifeSeconds = 7 * 24 * 60 * 60;
constexpr auto kGroup = "AutoLogin";

QString key(const char *name)
{
    return QString::fromLatin1(name);
}

} // namespace

bool AutoLoginStore::Remembered()
{
    //只读取是否允许自动登录的偏好，不代表当前还有能用的令牌。
    QSettings settings;
    settings.beginGroup(QString::fromLatin1(kGroup));
    return settings.value(key("remember"), true).toBool();
}

void AutoLoginStore::SetRemembered(bool on)
{
    QSettings settings;
    settings.beginGroup(QString::fromLatin1(kGroup));
    settings.setValue(key("remember"), on); //把设置写进本机配置。
}

bool AutoLoginStore::Load(Record &out)
{
    QSettings settings;
    settings.beginGroup(QString::fromLatin1(kGroup));
    if (!settings.value(key("remember"), true).toBool())
        return false;

    Record record;
    record.Email = settings.value(key("email")).toString(); //取出本次处理用的邮箱。
    record.Info.Uid = settings.value(key("uid")).toInt(); //取出本次处理用的用户 UID。
    record.Info.Token = settings.value(key("token")).toString(); //取出本次处理用的登录令牌。
    record.SavedAt = settings.value(key("savedAt")).toLongLong();

    if (record.Email.isEmpty() || record.Info.Token.isEmpty() || record.Info.Uid <= 0) {
        return false;
    }

    const qint64 now = QDateTime::currentSecsSinceEpoch(); //记录本次处理的时刻，用于下面的比较或入库。
    if (record.SavedAt <= 0 || now - record.SavedAt >= kTokenLifeSeconds)
        return false;

    out = record;
    return true;
}

void AutoLoginStore::Save(const Record &record)
{
    QSettings settings;
    settings.beginGroup(QString::fromLatin1(kGroup));
    settings.setValue(key("email"), record.Email); //把设置写进本机配置。
    settings.setValue(key("uid"), record.Info.Uid); //把设置写进本机配置。
    settings.setValue(key("token"), record.Info.Token);
    for (const char *obsolete : {"host", "port", "resHost", "resPort", "tokenProtected"})
        settings.remove(key(obsolete));
    settings.setValue(key("savedAt"), record.SavedAt); //把设置写进本机配置。
    settings.setValue(key("remember"), true); //把设置写进本机配置。
}

void AutoLoginStore::Clear()
{
    QSettings settings; //只清除已保存的登录资料，是否勾选记住由单独的偏好保存。
    settings.beginGroup(QString::fromLatin1(kGroup));
    for (const char *name : {"email", "uid", "host", "port", "token", "resHost", "resPort",
             "savedAt", "tokenProtected"})
        settings.remove(key(name));
}
