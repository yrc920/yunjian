import QtQuick
import YunJian

// 搜索输入和结果各有一个挂载位置。索引栏收起时仍用原来的输入和结果实例。

PopoverFrame {
    id: root
    // 外层把原搜索框挂到这里，浮层不创建第二份输入状态。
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
