#ifndef PAGEBRIDGE_H
#define PAGEBRIDGE_H

#include "shellbridge.h"

#include <QObject>
#include <QString>

//页面桥接对象的基类
//只定义一个导航契约：QML 里调 `bridge.go("register")`，交给应用外壳换页。
//页面不认识其他页面，也不持有导航状态。
class PageBridge : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

    //把认证页跳转交给 ShellBridge，后台请求没结束时留在当前页。
    Q_INVOKABLE void go(const QString &target)
    {
        //认证请求未结束时先留在当前页，防止异步结果写到错误页面。
        if (navigationBlocked())
            return;
        if (auto *shell = ShellBridge::instance())
            shell->go(target);
    }

protected:
    //走到这里没有完成操作，调用方按失败处理。
    //走到这里没有完成操作，调用方按失败处理。
    virtual bool navigationBlocked() const { return false; }
};

#endif // PAGEBRIDGE_H
