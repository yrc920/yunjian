#include "windowchrome.h"

#include <QObject>
#include <QWindow>

//Windows 保持原生标题栏：标题文字由系统绘制，深浅色由系统决定，这里无需处理。
#ifndef Q_OS_MACOS

//保留各平台共同的窗口装饰入口，平台不支持自定义时由系统绘制。

WindowChrome::WindowChrome(QObject *parent) : QObject(parent)
{
}

//没有 AppKit 窗口的平台保留同一调用入口，实际装饰继续由系统提供。
void WindowChrome::apply(QWindow *, bool)
{
}

#endif //!Q_OS_MACOS
