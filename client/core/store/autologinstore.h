#ifndef AUTOLOGINSTORE_H
#define AUTOLOGINSTORE_H

#include "network/types.h"

#include <QString>

//自动登录凭据：只保存服务端签发的令牌，不保存密码
//网关签发的令牌 7 天有效，退出登录或过期后自动登录会失败，退回手工输入密码。
//记录由 Qt 写入本机用户配置。启动时重新向网关查询服务地址。

//自动登录使用端点可重取的令牌，不需要记录密码。是否启用由登录页和本机偏好共同决定。

class AutoLoginStore
{
public:
    struct Record {
        QString Email;
        ServerInfo Info;
        qint64 SavedAt = 0; //Unix 秒，用来判断令牌是否还在有效期内
    };

    static bool Remembered(); //用户是否勾选了「自动登录」；没有设置过时默认开启
    static void SetRemembered(bool on);

    static bool Load(Record &out); //读取可用记录：未勾选、字段不全、超过 7 天都返回 false
    static void Save(const Record &record);
    static void Clear();
};

#endif // AUTOLOGINSTORE_H
