#include "cachekey.h"

#include <array>
#include <QRandomGenerator>

#if !defined(Q_OS_MACOS)
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QStandardPaths>
#endif

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
#include <QFile>
#include <QLockFile>
#include <QSaveFile>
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
