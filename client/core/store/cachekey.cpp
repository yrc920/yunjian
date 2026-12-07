#include "cachekey.h"

#include <array>
#include <QRandomGenerator>
#include <QStandardPaths>

#if !defined(Q_OS_MACOS)
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#endif

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
#include <QFile>
#include <QLockFile>
#include <QSaveFile>
#endif
#if defined(Q_OS_MACOS)
#include "core/config.h"
#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QSettings>

//平台实现只负责访问数据保护钥匙串，由这里处理账号与缓存文件的关系。
QByteArray ReadMacProtectedKey(const QString &account, const QByteArray &initialKey);
bool DeleteMacProtectedKey(const QString &account);
#endif
#if defined(Q_OS_WIN)
#include <QDir>
#include <QFileInfo>
#include <qt_windows.h>
#include <wincrypt.h>
#endif

namespace {
constexpr int kKeyBytes = 32;

QByteArray newKey()
{
    std::array<quint32, kKeyBytes / sizeof(quint32)> words{};
    QRandomGenerator::system()->fillRange(words.data(), words.size());
    return QByteArray(reinterpret_cast<const char *>(words.data()), kKeyBytes);
}

#if defined(Q_OS_MACOS)
QString protectedKeyMarker(const QString &databasePath)
{
    return databasePath + QStringLiteral(".keychain");
}

QString protectedKeyAccount(const QString &databasePath)
{
    const QFileInfo database(databasePath);
    return database.dir().dirName() + '/' + database.fileName();
}

QByteArray localKey(const QString &databasePath, bool create)
{
    //密钥随系统用户的私有目录保存。应用重新签名也能直接读，不需要钥匙串授权。
    QFile file(databasePath + QStringLiteral(".key"));
    QLockFile lock(file.fileName() + QStringLiteral(".lock"));
    if (create && !lock.tryLock(3000))
        return {};
    if (file.exists()) {
        if (!file.open(QIODevice::ReadOnly) || file.size() != kKeyBytes)
            return {};
        return file.read(kKeyBytes);
    }
    if (!create)
        return {};

    const auto key = newKey();
    QSaveFile output(file.fileName());
    const auto permissions = QFile::ReadOwner | QFile::WriteOwner;
    //先收紧权限再写入，文件提交时才对其他客户端进程可见。
    if (!output.open(QIODevice::WriteOnly) || !output.setPermissions(permissions) ||
        output.write(key) != key.size() || !output.commit())
        return {};
    return key;
}

QByteArray protectedKey(const QString &databasePath, bool create)
{
    const QString marker = protectedKeyMarker(databasePath);
    const QString file = databasePath + QStringLiteral(".key");
    QLockFile lock(file + QStringLiteral(".lock"));
    if (!lock.tryLock(3000))
        return {};

    //先在钥匙串保存同一把密钥，再提交标记，最后清理旧文件。数据库内容不必重写。
    const auto existing = localKey(databasePath, false);
    const bool marked = QFile::exists(marker);
    auto initial = marked ? QByteArray{} : existing;
    if (!marked && initial.isEmpty() && create)
        initial = newKey();
    const auto key = ReadMacProtectedKey(protectedKeyAccount(databasePath), initial);
    if (key.size() != kKeyBytes || (!existing.isEmpty() && key != existing))
        return {};
    if (!marked) {
        QSaveFile state(marker);
        if (!state.open(QIODevice::WriteOnly) || !state.commit())
            return {};
    }
    if (QFile::exists(file) && !QFile::remove(file))
        qWarning("Could not remove the previous local cache key file");
    return key;
}
#elif defined(Q_OS_WIN)
QByteArray dpapiKey(const QString &directory, bool create)
{
    const QDir dir(directory);
    QFile file(dir.filePath(QStringLiteral("cache-key.bin")));
    QLockFile lock(dir.filePath(QStringLiteral("cache-key.lock")));
    if (create && !lock.tryLock(3000))
        return {};

    if (file.exists()) {
        if (!file.open(QIODevice::ReadOnly) || file.size() > 4096)
            return {};
        QByteArray bytes = file.readAll();
        DATA_BLOB input{static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE *>(bytes.data())};
        DATA_BLOB output{};
        if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                CRYPTPROTECT_UI_FORBIDDEN, &output))
            return {};
        QByteArray key;
        if (output.cbData == kKeyBytes)
            key = QByteArray(reinterpret_cast<const char *>(output.pbData), kKeyBytes);
        SecureZeroMemory(output.pbData, output.cbData);
        LocalFree(output.pbData);
        return key;
    }
    if (!create)
        return {};

    QByteArray key = newKey();
    DATA_BLOB input{kKeyBytes, reinterpret_cast<BYTE *>(key.data())};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"YunJian cache key", nullptr, nullptr, nullptr,
            CRYPTPROTECT_UI_FORBIDDEN, &output))
        return {};
    QSaveFile protected_file(file.fileName());
    const bool saved = protected_file.open(QIODevice::WriteOnly) &&
        protected_file.write(reinterpret_cast<const char *>(output.pbData), output.cbData) ==
            output.cbData && protected_file.commit();
    LocalFree(output.pbData);
    return saved ? key : QByteArray{};
}
#endif
}

QByteArray LoadCacheKey(const QString &databasePath, bool create)
{
    if (databasePath.isEmpty())
        return {};
#if defined(Q_OS_MACOS)
    if (!QStandardPaths::isTestModeEnabled()) {
        QSettings settings(ClientConfigPath(), QSettings::IniFormat);
        if (QFile::exists(protectedKeyMarker(databasePath)) ||
            settings.value(QStringLiteral("Storage/macKeychain"), false).toBool())
            return protectedKey(databasePath, create);
    }
    return localKey(databasePath, create);
#else
    if (QStandardPaths::isTestModeEnabled()) {
        //测试用临时密钥验证 SQLite，跳过系统密钥服务。
        static QMutex mutex;
        static QHash<QString, QByteArray> keys;
        QMutexLocker lock(&mutex);
        if (create && !keys.contains(databasePath))
            keys.insert(databasePath, newKey());
        return keys.value(databasePath);
    }
#if defined(Q_OS_WIN)
    return dpapiKey(QFileInfo(databasePath).absolutePath(), create);
#else
    return {};
#endif
#endif
}

#ifdef Q_OS_MACOS
bool HasMacCacheKey(const QString &databasePath)
{
    return QFile::exists(databasePath + QStringLiteral(".key")) ||
           QFile::exists(protectedKeyMarker(databasePath));
}

bool RemoveMacCacheKeys(const QString &accountDirectory)
{
    bool removed = true;
    const QDir dir(accountDirectory);
    for (const auto &name : {QStringLiteral("chat.db"), QStringLiteral("chat-local.db")}) {
        const auto path = dir.filePath(name);
        if (QFile::exists(protectedKeyMarker(path)) &&
            !DeleteMacProtectedKey(protectedKeyAccount(path)))
            removed = false;
    }
    return removed;
}
#endif
