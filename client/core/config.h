#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QtGlobal>

//启动、日志和缓存共用客户端配置。macOS 的应用包把普通资源和可执行文件分开放。
inline QString ClientConfigPath()
{
    const QDir app_dir(QCoreApplication::applicationDirPath());
#if defined(Q_OS_MACOS)
    const QString bundled = app_dir.absoluteFilePath(QStringLiteral("../Resources/config.ini"));
    if (QFileInfo::exists(bundled))
        return bundled;
#endif
    return app_dir.filePath(QStringLiteral("config.ini"));
}
