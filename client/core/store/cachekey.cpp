#include "cachekey.h"

#include <array>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QRandomGenerator>
#include <QStandardPaths>

#if defined(Q_OS_MACOS)
#include <Security/Security.h>
#elif defined(Q_OS_WIN)
#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QSaveFile>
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
QByteArray keychainKey(int uid, bool create)
{
    const QByteArray account_name = QByteArray::number(uid);
    const auto account = CFStringCreateWithCString(nullptr, account_name.constData(),
        kCFStringEncodingUTF8);
    const auto query = CFDictionaryCreateMutable(nullptr, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, CFSTR("com.yunjian.client.local-cache"));
    CFDictionarySetValue(query, kSecAttrAccount, account);
    CFRelease(account);
    CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);

    CFTypeRef item = nullptr;
    const OSStatus status = SecItemCopyMatching(query, &item);
    QByteArray key;
    if (status == errSecSuccess && item && CFGetTypeID(item) == CFDataGetTypeID()) {
        const auto data = static_cast<CFDataRef>(item);
        if (CFDataGetLength(data) == kKeyBytes)
            key = QByteArray(reinterpret_cast<const char *>(CFDataGetBytePtr(data)), kKeyBytes);
    }
    if (item)
        CFRelease(item);

    if (status == errSecItemNotFound && create) {
        key = newKey();
        const auto data = CFDataCreate(nullptr,
            reinterpret_cast<const UInt8 *>(key.constData()), key.size());
        CFDictionaryRemoveValue(query, kSecReturnData);
        CFDictionarySetValue(query, kSecValueData, data);
        const OSStatus added = SecItemAdd(query, nullptr);
        CFRelease(data);
        if (added != errSecSuccess)
            key.clear();
        CFRelease(query);
        //两个进程同时首次登录时，以先写进钥匙串的密钥为准。
        return added == errSecDuplicateItem ? keychainKey(uid, false) : key;
    }
    CFRelease(query);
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

QByteArray LoadCacheKey(int uid, const QString &directory, bool create)
{
    if (uid <= 0)
        return {};
    if (QStandardPaths::isTestModeEnabled()) {
        //测试的临时库用本进程密钥，避免向开发机钥匙串写入测试账号。
        static QMutex mutex;
        static QHash<QString, QByteArray> keys;
        QMutexLocker lock(&mutex);
        if (create && !keys.contains(directory))
            keys.insert(directory, newKey());
        return keys.value(directory);
    }
#if defined(Q_OS_MACOS)
    return keychainKey(uid, create);
#elif defined(Q_OS_WIN)
    return dpapiKey(directory, create);
#else
    Q_UNUSED(create);
    return {};
#endif
}
