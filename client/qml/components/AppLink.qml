import QtQuick

// 文字本身就是操作入口，鼠标点击与键盘激活都发同一个信号。

// 轻量文字操作：默认次要色，悬停或聚焦时变主色并加下划线；危险操作用 danger。
Text {
    id: root
    property bool emphasize: false
    // 危险操作可以保留文字按钮的交互，只切换到危险色。
    property bool danger: false
    signal clicked()
    font.pixelSize: Theme.fontSmall
    color: area.containsMouse || activeFocus
        ? (root.danger ? Theme.danger : Theme.primary)
        : root.danger ? Theme.danger : root.emphasize ? Theme.textPrimary : Theme.textSecondary
    font.underline: area.containsMouse || activeFocus
    activeFocusOnTab: true
    Accessible.role: Accessible.Link
    Accessible.name: text
    Keys.onReturnPressed: clicked()
    Keys.onSpacePressed: clicked()
    MouseArea {
        id: area
        anchors.fill: parent
        anchors.margins: -4
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: root.clicked()
    }
}
