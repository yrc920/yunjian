import QtQuick
import YunJian

Item {
    id: root
    property bool canSend: false
    signal emojiRequested()
    signal imageRequested()
    signal videoRequested()
    signal fileRequested()
    signal sendRequested()

    height: 46

    Row {
        x: 6
        anchors.verticalCenter: parent.verticalCenter
        spacing: 2
        ToolIcon {
            kind: "emoji"
            usable: true
            Accessible.name: "表情"
            onClicked: root.emojiRequested()
        }
        ToolIcon {
            kind: "image"
            usable: true
            Accessible.name: "插入图片"
            onClicked: root.imageRequested()
        }
        ToolIcon {
            kind: "video"
            usable: true
            Accessible.name: "发送视频"
            onClicked: root.videoRequested()
        }
        ToolIcon {
            kind: "folder"
            usable: true
            Accessible.name: "发送文件"
            onClicked: root.fileRequested()
        }
    }

    Rectangle {
        id: sendButton
        Accessible.role: Accessible.Button
        Accessible.name: "发送消息"
        Accessible.onPressAction: if (enabled) root.sendRequested()
        anchors.right: parent.right
        anchors.rightMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        width: 38
        height: 38
        radius: 19
        enabled: root.canSend
        color: !enabled ? Theme.panelAlt
             : sendArea.pressed ? Theme.primaryPressed
             : sendArea.containsMouse ? Theme.primaryHover : Theme.primary
        scale: sendArea.pressed && enabled ? 0.94 : 1
        Behavior on color { ColorAnimation { duration: 120 } }
        Behavior on scale { NumberAnimation { duration: 90 } }
        activeFocusOnTab: enabled
        Keys.onReturnPressed: if (enabled) root.sendRequested()
        Keys.onSpacePressed: if (enabled) root.sendRequested()

        AppIcon {
            anchors.centerIn: parent
            name: "send"
            size: 18
            color: sendButton.enabled ? Theme.primaryText : Theme.textHint
        }

        MouseArea {
            id: sendArea
            anchors.fill: parent
            enabled: sendButton.enabled
            hoverEnabled: true
            cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
            onClicked: root.sendRequested()
        }

        AppToolTip {
            text: "发送（Enter）"
            hovered: sendArea.containsMouse
        }
    }
}
