import QtQuick
import QtQuick.Controls

// 返回和外观按钮留在页眉，下面的表单可以独立滚动。
// 窗口较矮时，键盘焦点进入卡片下方的字段会把它带进视口。
Item {
    id: root

    default property alias content: column.data
    property int formWidth: 328
    property bool backVisible: false
    signal backRequested()

    function revealFocusedControl() {
        // 只在焦点控件被滚动视口遮住时调整位置。
        const win = root.Window.window
        const focused = win ? win.activeFocusItem : null
        if (!root.visible || !focused || !scroll.interactive)
            return
        let control = focused
        while (control.parent && control.parent !== column)
            control = control.parent
        if (control.parent !== column)
            return
        const top = control.mapToItem(scroll.contentItem, 0, 0).y
        const bottom = top + control.height
        if (top < scroll.contentY + 8)
            scroll.contentY = Math.max(0, top - 8)
        else if (bottom > scroll.contentY + scroll.height - 8)
            scroll.contentY = Math.min(scroll.contentHeight - scroll.height, bottom - scroll.height + 8)
    }

    data: [
        Connections {
            target: root.Window.window
            function onActiveFocusItemChanged() { Qt.callLater(root.revealFocusedControl) }
        },
        Rectangle {
            anchors.fill: parent
            color: Theme.desk
        },
        // 返回登录：固定在卡片左上角，与表单共用 32px 内缘
        Item {
            visible: root.backVisible
            x: 30
            y: 22
            width: backLabel.implicitWidth + 30
            height: 32
            z: 2
            activeFocusOnTab: visible
            Accessible.role: Accessible.Button
            Accessible.name: "返回登录"
            Accessible.onPressAction: root.backRequested()
            Keys.onReturnPressed: root.backRequested()
            Keys.onSpacePressed: root.backRequested()

            AppIcon {
                id: backIcon
                x: 0
                anchors.verticalCenter: parent.verticalCenter
                name: "back"
                size: 14
                color: backArea.containsMouse || parent.activeFocus ? Theme.textPrimary : Theme.textSecondary
            }
            Text {
                id: backLabel
                x: 20
                anchors.verticalCenter: parent.verticalCenter
                text: "返回登录"
                color: backArea.containsMouse || parent.activeFocus ? Theme.textPrimary : Theme.textSecondary
                font.pixelSize: Theme.fontSmall
                font.underline: parent.activeFocus
            }
            MouseArea {
                id: backArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: root.backRequested()
            }
        },

        Rectangle {
            id: card
            anchors.fill: parent
            anchors.margins: 14
            radius: Theme.dialogRadius
            color: Theme.panelBg
            border.width: 1
            border.color: Theme.line
        },
        Flickable {
            id: scroll
            anchors.fill: card
            // 短窗口滚动时，表单不会滑到固定的返回入口下面。
            anchors.topMargin: root.backVisible ? 48 : 24
            clip: true
            contentWidth: width
            contentHeight: Math.max(height, column.y + column.height + 16)
            interactive: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            onHeightChanged: Qt.callLater(root.revealFocusedControl)
            ScrollBar.vertical: AppScrollBar {}

            Column {
                id: column
                width: Math.min(root.formWidth, scroll.width - 48)
                x: (scroll.width - width) / 2
                y: Math.max(8, (scroll.height - height - 16) / 2)
                spacing: 0
            }
        }
    ]
}
