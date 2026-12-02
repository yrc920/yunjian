import QtQuick
import QtQuick.Controls.Basic as BasicControls
import YunJian

// 回到最新和未读提示放在时间线边缘，消息增删时不占用列表行。

Item {
    id: root
    property int newCount: 0
    property bool canJump: false
    signal activated()

    height: 40
    z: 20

    BasicControls.Button {
        id: latest
        // 有新消息时用下方带数量的提示代替普通回到底部按钮。
        visible: root.canJump && root.newCount === 0
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        width: 40
        height: 40
        Accessible.name: "回到最新消息"
        onClicked: root.activated()
        background: Rectangle {
            radius: width / 2
            color: latest.hovered ? Theme.panelAlt : Theme.panelBg
            border.color: latest.activeFocus ? Theme.focusRing : Theme.line
        }
        contentItem: Item {
            AppIcon {
                anchors.centerIn: parent
                name: "chevronRight"
                size: 16
                rotation: 90
                color: Theme.textSecondary
            }
        }
    }

    BasicControls.Button {
        id: newMessages
        visible: root.newCount > 0
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        height: 30
        horizontalPadding: 15
        text: (root.newCount > 99 ? "99+" : root.newCount) + " 条新消息"
        onClicked: root.activated()
        background: Rectangle {
            radius: height / 2
            color: newMessages.hovered ? Theme.panelAlt : Theme.panelBg
            border.color: newMessages.activeFocus ? Theme.focusRing : Theme.accent
        }
        contentItem: Text {
            text: newMessages.text
            verticalAlignment: Text.AlignVCenter
            horizontalAlignment: Text.AlignHCenter
            color: Theme.accent
            font.pixelSize: Theme.fontCaption
        }
    }
}
