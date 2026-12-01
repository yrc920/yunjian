import QtQuick
import YunJian

Rectangle {
    id: root
    property string title
    property alias inputSlot: searchSlot
    property alias resultsSlot: results
    signal closeRequested()

    radius: Theme.dialogRadius
    color: Theme.surfaceFloating
    border.color: Theme.line
    clip: true

    MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons }

    PageHeader {
        id: heading
        title: root.title
        inset: 14
        height: 40
    }
    ToolIcon {
        kind: "close"
        label: "关闭搜索"
        usable: true
        anchors.right: parent.right
        anchors.rightMargin: 10
        anchors.verticalCenter: heading.verticalCenter
        onClicked: root.closeRequested()
    }
    Item {
        id: searchSlot
        x: 12
        y: heading.height + 8
        width: parent.width - 24
        height: 36
    }
    Item {
        id: results
        anchors.top: searchSlot.bottom
        anchors.topMargin: 8
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottomMargin: 8
        clip: true
    }
}
