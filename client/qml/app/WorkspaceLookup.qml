import QtQuick
import YunJian

PopoverFrame {
    id: root
    property alias inputSlot: searchSlot
    property alias resultsSlot: results

    Item {
        id: searchSlot
        parent: root.body
        x: 12
        y: 8
        width: parent.width - 24
        height: 36
    }
    Item {
        id: results
        parent: root.body
        anchors.top: searchSlot.bottom
        anchors.topMargin: 8
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottomMargin: 8
        clip: true
    }
}
