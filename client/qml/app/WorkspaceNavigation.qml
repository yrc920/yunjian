import QtQuick
import YunJian

// 三个区域入口和本人头像共享纵向位置，列表栏收起也不会改变切页方式。

Rectangle {
    required property ChatBridge controller

    color: Theme.spine

    // 书脊顶端垂下一小段书签：占住左上角，和云笺的气质一致，又不写任何文字
    SpineRibbon {
        anchors.horizontalCenter: parent.horizontalCenter
        y: 0
        width: 16
        height: 38
    }

    // 两个一级入口带文字标签；顶部不放品牌图标，避免被读成应用 logo
    Column {
        y: 60
        anchors.horizontalCenter: parent.horizontalCenter
        spacing: 8
        SideButton {
            kind: "chat"
            showLabel: true
            active: controller.mode === ChatBridge.ChatMode
            badge: controller.unreadTotal
            onClicked: controller.showChatMode()
        }
        SideButton {
            kind: "contact"
            showLabel: true
            active: controller.mode === ChatBridge.ContactMode
            badge: controller.applies.pendingCount
            onClicked: controller.showContactMode()
        }
    }

    SideButton {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: ownAvatar.top
        anchors.bottomMargin: 12
        kind: "settings"
        showLabel: true
        active: controller.mode === ChatBridge.SettingsMode
        onClicked: controller.showSettings()
    }

    // 点击头像直接进入个人资料。
    Avatar {
        id: ownAvatar
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 32
        anchors.horizontalCenter: parent.horizontalCenter
        width: 38
        height: 38
        radius: 10
        source: controller.myIcon
        name: controller.myName
        border.width: activeFocus ? 2 : 1
        border.color: activeFocus ? Theme.spineText : Theme.spineMuted
        activeFocusOnTab: true
        Accessible.role: Accessible.Button
        Accessible.name: "打开个人资料"
        Accessible.onPressAction: controller.openMyProfile()
        Keys.onSpacePressed: controller.openMyProfile()
        Keys.onReturnPressed: controller.openMyProfile()
        MouseArea {
            id: ownArea
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: controller.openMyProfile() // 本人头像直达个人资料，不先停留在设置列表。
        }
        AppToolTip {
            text: "个人资料"
            hovered: ownArea.containsMouse
        }
    }

    // 深色下书脊与索引都很暗，靠这条 1px 棱线保住“书脊”的边界；浅色为透明
    Rectangle {
        anchors.right: parent.right
        width: 1
        height: parent.height
        color: Theme.spineEdge
    }
}
