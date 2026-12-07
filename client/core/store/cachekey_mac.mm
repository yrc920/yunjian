#include "cachekey.h"

#import <LocalAuthentication/LocalAuthentication.h>
#import <Security/Security.h>

namespace {
NSMutableDictionary *keyQuery(const QString &account)
{
    LAContext *context = [[LAContext alloc] init];
    context.interactionNotAllowed = YES; //钥匙串锁定时返回失败，登录流程不弹系统认证框。
    return [@{
        (__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
        (__bridge id)kSecAttrService : @"com.yunjian.client.cache",
        (__bridge id)kSecAttrAccount : account.toNSString(),
        (__bridge id)kSecUseDataProtectionKeychain : @YES,
        (__bridge id)kSecUseAuthenticationContext : context,
    } mutableCopy];
}

QByteArray readKey(NSMutableDictionary *query, OSStatus &status)
{
    query[(__bridge id)kSecReturnData] = @YES;
    CFTypeRef result = nullptr;
    status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
    id value = CFBridgingRelease(result);
    if (status != errSecSuccess || ![value isKindOfClass:NSData.class])
        return {};
    NSData *data = value;
    return {static_cast<const char *>(data.bytes), static_cast<qsizetype>(data.length)};
}
}

QByteArray cache_key::ReadMacProtectedKey(const QString &account, const QByteArray &initialKey)
{
    @autoreleasepool {
        auto *query = keyQuery(account);
        OSStatus status = errSecSuccess;
        auto key = readKey(query, status);
        if (status != errSecItemNotFound || initialKey.isEmpty())
            return key;

        //仅首次使用时创建设备专用项，之后由同一签名身份随系统解锁读取。
        [query removeObjectForKey:(__bridge id)kSecReturnData];
        query[(__bridge id)kSecAttrAccessible] =
            (__bridge id)kSecAttrAccessibleWhenUnlockedThisDeviceOnly;
        query[(__bridge id)kSecValueData] = [NSData dataWithBytes:initialKey.constData()
                                                        length:initialKey.size()];
        status = SecItemAdd((__bridge CFDictionaryRef)query, nullptr);
        if (status == errSecSuccess)
            return initialKey;
        return status == errSecDuplicateItem ? readKey(keyQuery(account), status) : QByteArray{};
    }
}

bool cache_key::DeleteMacProtectedKey(const QString &account)
{
    @autoreleasepool {
        const auto status = SecItemDelete((__bridge CFDictionaryRef)keyQuery(account));
        return status == errSecSuccess || status == errSecItemNotFound;
    }
}
