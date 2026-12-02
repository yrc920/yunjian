import QtQuick
import QtQuick.Controls.Basic
import YunJian

// 各处滚动面板共用同样的细轨和滑块，是否需要显示由 Qt 滚动区域判断。

ScrollBar {
    id: root
    policy: ScrollBar.AsNeeded
    padding: 2
    implicitWidth: 8
    contentItem: Rectangle {
        implicitWidth: 4
        // 滑块保持窄轨可辨认，右侧内容不用为宽滚动条留出额外栏位。
        radius: 2
        color: Theme.textHint
        opacity: root.size < 1 ? (root.active ? 0.8 : 0.5) : 0
    }
}
