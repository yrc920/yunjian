import QtQuick
import QtQuick.Controls

// 单聊和群聊共用这行。开关只显示已经保存的状态，点击交给调用方。
AbstractButton {
    id: root

    property bool muted: false
    property bool pending: false
    property string description: "开启后不弹出消息通知"

    implicitHeight: Math.max(58, labels.implicitHeight + 18)
    padding: 0
    focusPolicy: Qt.StrongFocus
    enabled: !pending
    text: "消息免打扰"
    Accessible.role: Accessible.CheckBox
    Accessible.name: text
    Accessible.description: hint.text
    Accessible.checkable: true
    Accessible.checked: muted
    Keys.onReturnPressed: if (root.enabled) root.clicked()
    Keys.onEnterPressed: if (root.enabled) root.clicked()

    background: Rectangle {
        color: "transparent"
        radius: Theme.controlRadius
        border.width: root.visualFocus ? 1 : 0
        border.color: Theme.focusRing
    }

    contentItem: Item {
        Column {
            id: labels
            anchors.left: parent.left
            anchors.right: track.left
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter
            spacing: 3

            Text {
                text: root.text
                color: Theme.textPrimary
                font.pixelSize: Theme.fontBody
            }
            Text {
                id: hint
                width: parent.width
                text: root.pending ? "正在保存…" : root.description
                color: Theme.textHint
                font.pixelSize: Theme.fontCaption
                wrapMode: Text.Wrap
            }
        }

        Rectangle {
            id: track
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            width: 42
            height: 24
            radius: height / 2
            color: root.muted ? Theme.primary : Theme.fieldBg
            border.width: 1
            border.color: root.muted ? Theme.primary : Theme.fieldBorder

            Rectangle {
                width: 18
                height: 18
                radius: height / 2
                y: 2
                x: root.muted ? parent.width - width - 2 : 2
                color: root.muted ? Theme.primaryText : Theme.textHint
                Behavior on x { NumberAnimation { duration: 120 } }
            }
        }
    }

    HoverHandler {
        cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
    }
}
