#include "windowchrome.h"

#include <QGuiApplication>
#include <QString>

#ifdef YUNJIAN_WINDOWKIT
#include <QWKQuick/quickwindowagent.h>
#endif

WindowChrome::WindowChrome(QObject *parent) : QObject(parent)
{
}

bool WindowChrome::available() const
{
#ifdef YUNJIAN_WINDOWKIT
    const QString platform = QGuiApplication::platformName();
    return platform == QStringLiteral("cocoa") || platform == QStringLiteral("windows");
#else
    return false;
#endif
}

bool WindowChrome::setup(QQuickWindow *window, QQuickItem *dragArea, QQuickItem *nativeButtons,
    QQuickItem *minimize, QQuickItem *maximize, QQuickItem *close)
{
#ifdef YUNJIAN_WINDOWKIT
    // 离屏插件没有原生窗口句柄，保留默认外框以便测试和启动。
    if (!window || !dragArea || !available())
        return false;
    auto *agent = new QWK::QuickWindowAgent(window);
    if (!agent->setup(window)) {
        delete agent;
        return false;
    }

    agent->setTitleBar(dragArea);
#ifdef Q_OS_MACOS
    agent->setWindowAttribute(QStringLiteral("no-system-buttons"), false);
    //收紧红绿灯之间的空隙，让整组按钮在书脊上居中，保留系统按钮的尺寸和行为。
    agent->setWindowAttribute(QStringLiteral("system-button-gap"), 4);
    agent->setSystemButtonArea(nativeButtons); //位置随页面布局变化，按钮本身由 Cocoa 绘制。
    Q_UNUSED(minimize);
    Q_UNUSED(maximize);
    Q_UNUSED(close);
#else
    Q_UNUSED(nativeButtons);
    // 系统能识别最大化按钮的实际位置，例如用于 Windows 11 的贴靠布局。
    using Role = QWK::WindowAgentBase;
    agent->setSystemButton(Role::Minimize, minimize);
    agent->setSystemButton(Role::Maximize, maximize);
    agent->setSystemButton(Role::Close, close);
#endif
    return true;
#else
    Q_UNUSED(window);
    Q_UNUSED(dragArea);
    Q_UNUSED(nativeButtons);
    Q_UNUSED(minimize);
    Q_UNUSED(maximize);
    Q_UNUSED(close);
    return false;
#endif
}

void WindowChrome::setDark(QQuickWindow *window, bool dark)
{
#if defined(YUNJIAN_WINDOWKIT) && defined(Q_OS_WIN)
    if (window) {
        if (auto *agent = window->findChild<QWK::QuickWindowAgent *>(Qt::FindDirectChildrenOnly))
            agent->setWindowAttribute(QStringLiteral("dark-mode"), dark);
    }
#else
    Q_UNUSED(window);
    Q_UNUSED(dark);
#endif
}
