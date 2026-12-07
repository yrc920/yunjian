#ifndef WINDOWCHROME_H
#define WINDOWCHROME_H

#include <QObject>
#include <QQuickItem>
#include <QQuickWindow>
#include <QtQml/qqmlregistration.h>

//QML 提供拖动区和按钮位置，QWindowKit 负责在系统窗口中识别这些区域。
class WindowChrome : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    explicit WindowChrome(QObject *parent = nullptr);

    //窗口首次显示前注册一次。Mac 使用 nativeButtons，Windows 使用三个 QML 按钮。
    Q_INVOKABLE bool setup(QQuickWindow *window, QQuickItem *dragArea, QQuickItem *nativeButtons,
        QQuickItem *minimize, QQuickItem *maximize, QQuickItem *close);
    Q_INVOKABLE void setDark(QQuickWindow *window, bool dark); //同步 Windows 的原生边框外观。

private:
    bool available() const; //只有 Cocoa 或 Windows 窗口才启用自定义外框。
#ifdef Q_OS_MACOS
    //窗口可见或大小变化后调整红绿灯，由窗口持有布局定时器。
    static void adjustMacButtons(QQuickWindow *window);
#endif
};

#endif // WINDOWCHROME_H
