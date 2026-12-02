import QtQuick

// 搜索和筛选窗共用这段页头、关闭和边框。正文尺寸与内容交给调用方。

Rectangle {
    id: root

    required property string title
    property string closeLabel: "关闭搜索"
    // 调用方只在正文区域放内容，标题和关闭键不随正文滚动。
    property alias body: content
    signal closeRequested()

    radius: Theme.panelRadius
    color: Theme.surfaceFloating
    border.width: 1
    border.color: Theme.fieldBorder
    clip: true
    Keys.onEscapePressed: root.closeRequested()

    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons }

    Rectangle {
        id: header
        x: root.border.width
        y: root.border.width
        width: root.width - 2 * x
        height: 40
        radius: root.radius - root.border.width
        color: Theme.panelAlt

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: header.radius
            color: header.color
        }
        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 1
            color: Theme.line
        }

        Text {
            anchors.left: parent.left
            anchors.leftMargin: 12
            anchors.right: closeButton.left
            anchors.rightMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            text: root.title
            elide: Text.ElideRight
            color: Theme.textPrimary
            font.pixelSize: Theme.fontBody
            font.weight: Font.DemiBold
        }
        ToolIcon {
            id: closeButton
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            width: 28
            height: 28
            iconSize: 16
            kind: "close"
            label: root.closeLabel
            usable: true
            highlightColor: Theme.selected
            onClicked: root.closeRequested()
        }
    }

    Item {
        id: content
        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: root.border.width
        anchors.rightMargin: root.border.width
        anchors.bottomMargin: root.border.width
        clip: true
    }
}
