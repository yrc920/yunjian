import QtQuick
import YunJian

// 三个区域入口和本人头像共享纵向位置，列表栏收起也不会改变切页方式。

Rectangle {
    id: navigation
    required property ChatBridge controller
    property bool nativeButtonsAtTop: false

    color: Theme.spine

    function isDragSpace(point: point): bool {
        if (!contains(point))
            return false
        for (const item of [chatLink, contactsLink, settingsLink, ownAvatar]) {
            if (item.contains(mapToItem(item, point.x, point.y)))
                return false
        }
        return true
    }

    // macOS 的书签从红绿灯下方起笔，其它平台从侧栏上沿垂下。
    SpineRibbon {
        id: ribbon
        anchors.horizontalCenter: parent.horizontalCenter
        y: navigation.nativeButtonsAtTop ? 38 : 0
        width: navigation.nativeButtonsAtTop ? 14 : 16
        height: navigation.nativeButtonsAtTop ? 40 : 46
        opacity: navigation.nativeButtonsAtTop ? 0.72 : 1
    }

    // 两个一级入口带文字标签；顶部不放品牌图标，避免被读成应用 logo
    Column {
        id: mainLinks
        width: Math.min(56, navigation.width - 10)
        anchors.top: ribbon.bottom
        anchors.topMargin: 16
        anchors.horizontalCenter: parent.horizontalCenter
        spacing: 8
        SideButton {
            id: chatLink
            width: parent.width
            kind: "chat"
            showLabel: true
            active: controller.mode === ChatBridge.ChatMode
            badge: controller.unreadTotal
            onClicked: controller.showChatMode()
        }
        SideButton {
            id: contactsLink
            width: parent.width
            kind: "contact"
            showLabel: true
            active: controller.mode === ChatBridge.ContactMode
            badge: controller.applies.pendingCount
            onClicked: controller.showContactMode()
        }
    }

    SideButton {
        id: settingsLink
        width: mainLinks.width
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
