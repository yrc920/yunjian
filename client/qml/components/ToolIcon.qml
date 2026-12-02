import QtQuick

// 图标平时保持轻量，焦点和悬停时显示操作区，点击和键盘使用同一个动作。

// 编辑区工具入口，未实现的动作保持不可用。
Rectangle {
    id: root

    property string kind: "emoji"
    property string label: ""
    property int iconSize: 19
    // 不可用的入口不接收键盘和指针激活。
    property bool usable: false
    property color highlightColor: Theme.panelAlt
    signal clicked()

    readonly property string tipText: label.length > 0 ? label : kind === "emoji" ? "表情"
        : kind === "image" ? "插入图片"
        : kind === "video" ? "发送视频"
        : kind === "folder" ? "发送文件"
        : kind === "close" ? "移除" : kind

    width: 32
    height: 32
    radius: Theme.controlRadius
    activeFocusOnTab: usable
    color: usable && (area.containsMouse || activeFocus) ? highlightColor : "transparent"
    opacity: usable ? 1 : 0.42
    Accessible.role: Accessible.Button
    Accessible.name: root.tipText
    Accessible.onPressAction: if (root.usable) root.clicked()
    Keys.onSpacePressed: if (usable) clicked()
    Keys.onReturnPressed: if (usable) clicked()

    AppToolTip {
        text: root.tipText
        hovered: area.containsMouse
    }

    AppIcon {
        anchors.centerIn: parent
        size: root.iconSize
        name: root.kind
        color: Theme.textSecondary
    }

    MouseArea {
        id: area
        anchors.fill: parent
        enabled: root.usable
        hoverEnabled: true
        cursorShape: root.usable ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: root.clicked()
    }
}
