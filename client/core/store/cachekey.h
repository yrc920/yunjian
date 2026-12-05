#pragma once

#include <QByteArray>
#include <QString>

//按缓存库路径读取密钥。只有新库和明文库转换时才允许创建。
//macOS 密钥文件只允许系统用户读取，Windows 使用 DPAPI。取不到时返回空。
QByteArray LoadCacheKey(const QString &databasePath, bool create);
