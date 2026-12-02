import QtQuick
import QtQuick.Controls
import YunJian

// 选择一个标签就立即应用过滤。列表较长时在浮窗正文内滚动。

// 标签筛选浮层：标签条放不下时从「更多」展开，避免把一行挤成横向滚动。
// 选中即生效并关闭；点浮层空白或按 Esc 收起。
PopoverFrame {
    id: root

    required property ChatBridge controller
    signal tagChosen(string tag)
    signal dismissed()

    title: "按标签筛选"
    closeLabel: "关闭标签筛选"
    onCloseRequested: root.dismissed()
    focus: true

    readonly property int rowHeight: 37
    // 首项固定是「全部」，后面是全部标签；用同一种行结构，选中判断只看 tag 是否为空
    readonly property var rows: {
        const list = [{ tag: "", label: "全部" }]
        const options = controller.tagOptions
        for (let i = 0; i < options.length; ++i)
            list.push({ tag: options[i], label: options[i] })
        return list
    }

    implicitHeight: Math.min(340, body.y + listView.contentHeight + 16 + border.width)
    height: implicitHeight

    // 空白区域负责收起；列表行在它上层，点击不会被这里截走
    MouseArea {
        parent: root.body
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onClicked: root.dismissed()
    }

    Flickable {
        id: listView
        parent: root.body
        anchors.fill: parent
        anchors.margins: 8
        contentWidth: width
        contentHeight: listColumn.height
        clip: true
        interactive: contentHeight > height
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: AppScrollBar {}

        Column {
            id: listColumn
            width: listView.width
            spacing: 1

            Repeater {
                model: root.rows

                delegate: Rectangle {
                    id: rowItem
                    width: listColumn.width
                    height: root.rowHeight
                    radius: Theme.controlRadius
                    color: rowArea.containsMouse ? Theme.selected : "transparent"
                    // 对勾反映联系人列表当前使用的标签条件。
                    readonly property bool chosen: root.controller.tagFilter === modelData.tag

                    Text {
                        x: 10
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 44
                        text: modelData.label
                        textFormat: Text.PlainText
                        color: rowItem.chosen ? Theme.textPrimary : Theme.textSecondary
                        font.pixelSize: Theme.fontBody
                        font.weight: rowItem.chosen ? Font.DemiBold : Font.Normal
                        elide: Text.ElideRight
                    }
                    AppIcon {
                        visible: rowItem.chosen
                        anchors.right: parent.right
                        anchors.rightMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        name: "check"
                        size: 14
                        color: Theme.primary
                    }
                    MouseArea {
                        id: rowArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.tagChosen(modelData.tag)
                    }
                }
            }
        }
    }
}
