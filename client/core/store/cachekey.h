#pragma once

#include <QByteArray>
#include <QString>

//按本机系统用户与云笺账号取缓存密钥。只有新库和明文库转换时才允许创建。
//macOS 使用钥匙串，Windows 使用当前系统用户的 DPAPI。取不到密钥时返回空。
QByteArray LoadCacheKey(int uid, const QString &directory, bool create);
