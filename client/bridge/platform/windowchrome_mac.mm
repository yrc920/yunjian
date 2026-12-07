#include "windowchrome.h"

#include <array>
#include <QTimer>

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

namespace {
void layoutButtons(QQuickWindow *window)
{
    if (!window->isVisible())
        return;

    auto *view = reinterpret_cast<NSView *>(window->winId());
    auto *nativeWindow = view.window;
    auto *middle = [nativeWindow standardWindowButton:NSWindowMiniaturizeButton];
    const bool fullScreen = nativeWindow.styleMask & NSWindowStyleMaskFullScreen;
    constexpr std::array kinds{
        NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton};
    constexpr CGFloat scale = 0.9;
    constexpr CGFloat step = 18;

    for (int index = 0; index < static_cast<int>(kinds.size()); ++index) {
        auto *button = [nativeWindow standardWindowButton:kinds[index]];
        if (!button)
            continue;
        if (fullScreen) {
            button.layer.transform = CATransform3DIdentity;
            continue;
        }

        //以黄色按钮为中心收紧布局。原生点击区保持原来的宽高。
        if (middle && button.superview == middle.superview) {
            auto origin = button.frame.origin;
            origin.x = NSMidX(middle.frame) + (index - 1) * step - NSWidth(button.frame) / 2;
            if (!NSEqualPoints(origin, button.frame.origin))
                [button setFrameOrigin:origin];
        }
        button.wantsLayer = YES;
        auto *layer = button.layer;
        const auto anchor = layer.anchorPoint;
        auto transform = CATransform3DMakeScale(scale, scale, 1.0);
        //补齐角落锚点引起的位移，让圆点绕自己的中心缩小。
        transform.m41 = (0.5 - anchor.x) * NSWidth(button.bounds) * (1.0 - scale);
        transform.m42 = (0.5 - anchor.y) * NSHeight(button.bounds) * (1.0 - scale);
        layer.transform = transform;
    }
}
}

void WindowChrome::adjustMacButtons(QQuickWindow *window)
{
    //合并一次 Qt 几何变化中的信号，等 AppKit 布局结束再调整按钮。
    auto *layout = new QTimer(window);
    layout->setSingleShot(true);
    QObject::connect(layout, &QTimer::timeout, window, [window] { layoutButtons(window); });
    QObject::connect(window, &QWindow::visibilityChanged, layout, qOverload<>(&QTimer::start));
    QObject::connect(window, &QWindow::widthChanged, layout, qOverload<>(&QTimer::start));
    QObject::connect(window, &QWindow::heightChanged, layout, qOverload<>(&QTimer::start));
    layout->start();
}
