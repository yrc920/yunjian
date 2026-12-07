#pragma once

#include <QByteArray>
#include <QString>

//按缓存库路径读取密钥。只有新库和明文库转换时才允许创建。
//macOS 可选数据保护钥匙串，默认使用仅当前用户可读的文件。Windows 使用 DPAPI。
//取不到密钥时返回空，调用方可继续使用会话的内存数据。
QByteArray LoadCacheKey(const QString &databasePath, bool create);

#ifdef Q_OS_MACOS
//密钥文件和钥匙串标记都可用于识别由本应用管理的缓存库。
bool HasMacCacheKey(const QString &databasePath);
bool RemoveMacCacheKeys(const QString &accountDirectory); //注销时清理本设备的钥匙串项。

namespace cache_key {
//仅当钥匙串项不存在且提供初始密钥时才写入。系统需要交互时返回空。
QByteArray ReadMacProtectedKey(const QString &account, const QByteArray &initialKey);
bool DeleteMacProtectedKey(const QString &account); //钥匙串项已经不存在时也返回成功。
}
#endif
