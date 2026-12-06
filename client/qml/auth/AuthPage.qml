import QtQuick
import QtQuick.Controls

// 认证页共用单列排版。返回入口固定在上方，短窗口只滚动表单。
Item {
    id: root

    default property alias content: column.data
    property int formWidth: 320
    property bool backVisible: false
    readonly property real contentWidth: Math.min(formWidth, width - 56)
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
        // 返回放在表单左边缘，和上方的系统按钮错开。
        Item {
            visible: root.backVisible
            x: (root.width - root.contentWidth) / 2
            y: 7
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

        Flickable {
            id: scroll
            anchors.fill: parent
            anchors.topMargin: root.backVisible ? 42 : 12
            anchors.bottomMargin: 12
            clip: true
            contentWidth: width
            contentHeight: Math.max(height, column.y + column.height + 8)
            interactive: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            onHeightChanged: Qt.callLater(root.revealFocusedControl)
            ScrollBar.vertical: AppScrollBar {}

            Column {
                id: column
                width: root.contentWidth
                x: (scroll.width - width) / 2
                // 正常高度上下均分留白。内容变长时从顶部开始滚动。
                y: Math.max(8, (scroll.height - height) / 2)
                spacing: 0
            }
        }
    ]
}
