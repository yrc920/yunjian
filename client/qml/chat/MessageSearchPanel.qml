import QtQuick
import QtQuick.Controls
import YunJian

// 搜索词和当前范围留在浮层内。选中结果后把原会话和消息号交给 bridge 定位。

// 消息搜索：检索本机已同步的文本消息，点结果回到原会话并定位到那一条。
// 面板只负责输入与展示，查询、会话切换、上下文装载都在 ChatBridge 里。
FocusScope {
    id: root
    anchors.fill: parent
    visible: open
    z: 90
    focus: open

    property var controller: null
    property bool open: false
    property double currentThreadId: 0
    property int currentKind: 1
    // 范围：默认只搜当前会话（从聊天页进来时一定有），没有当前会话才退到全部
    property bool currentOnly: true
    readonly property string query: input.text.trim()
    readonly property int resultCount: controller ? controller.messageSearchCount : 0
    readonly property bool historySyncing: controller ? controller.historySyncing : false
    readonly property bool searching: controller ? controller.messageSearchPending : false
    signal closeRequested()
    Keys.onEscapePressed: root.closeRequested()

    onOpenChanged: {
        if (open) {
            currentOnly = currentThreadId > 0
            input.setText("") // 更新组件或剪贴板中的文本。
            if (controller)
                controller.clearMessageSearch()
            Qt.callLater(input.forceInputFocus)
        } else {
            debounce.stop()
            if (controller)
                controller.clearMessageSearch()
        }
    }

    function runSearch() {
        // 当前词和搜索范围一起提交；空词恢复提示，不发查询。
        if (!controller)
            return
        if (query.length === 0) {
            controller.clearMessageSearch()
            return
        }
        controller.searchMessages(query, currentOnly)
    }

    onHistorySyncingChanged: if (open && !historySyncing && query.length > 0) runSearch()

    function chooseScope(only) {
        if (currentOnly === only)
            return
        currentOnly = only
        if (query.length > 0)
            runSearch()
        Qt.callLater(input.forceInputFocus)
    }

    function openResult(result) {
        // 打开响应。
        if (!controller || !result)
            return
        controller.openMessageResult(result.threadId, result.kind, result.peerUid, result.messageId)
        root.closeRequested()
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.overlay
        MouseArea {
            anchors.fill: parent
            onClicked: root.closeRequested()
        }
    }

    Rectangle {
        id: panel
        anchors.centerIn: parent
        width: Math.min(700, parent.width - 48)
        height: Math.min(560, parent.height - 32)
        radius: Theme.dialogRadius
        color: Theme.surfaceFloating
        border.width: 1
        border.color: Theme.line

        // 面板自身吞掉点击，避免点输入区时被背景层关闭
        MouseArea { anchors.fill: parent }

        Item {
            id: head
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 20
            height: 38

            SearchField {
                id: input
                anchors.left: parent.left
                anchors.right: closeButton.left
                anchors.rightMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                placeholder: "搜索消息内容"
                inputObjectName: "messageSearchInput"
                onTextEdited: debounce.restart()
                onAccepted: root.runSearch()
                onEscapePressed: root.closeRequested()
                onClearRequested: {
                    input.setText("") // 更新组件或剪贴板中的文本。
                    if (root.controller)
                        root.controller.clearMessageSearch()
                    debounce.stop()
                    input.forceInputFocus()
                }
            }

            ToolIcon {
                id: closeButton
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: 34
                height: 34
                kind: "close"
                label: "关闭消息搜索"
                usable: true
                onClicked: root.closeRequested()
            }
        }

        Row {
            id: scopeRow
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: head.bottom
            anchors.leftMargin: 20
            anchors.rightMargin: 20
            anchors.topMargin: 12
            spacing: 8

            Repeater {
                model: ["当前会话", "全部会话"]
                Rectangle {
                    required property int index
                    required property string modelData
                    readonly property bool only: index === 0
                    readonly property bool selected: root.currentOnly === only
                    width: 78
                    height: 28
                    radius: 14
                    enabled: !only || root.currentThreadId > 0
                    opacity: enabled ? 1 : 0.45
                    activeFocusOnTab: enabled
                    color: selected || scopeArea.containsMouse ? Theme.selected : "transparent"
                    border.width: activeFocus ? 2 : 1
                    border.color: activeFocus ? Theme.focusRing : selected ? Theme.primary : Theme.line
                    Accessible.role: Accessible.RadioButton
                    Accessible.name: modelData
                    Accessible.checked: selected
                    Accessible.onPressAction: root.chooseScope(only)
                    Keys.onReturnPressed: root.chooseScope(only)
                    Keys.onSpacePressed: root.chooseScope(only)
                    Text {
                        anchors.centerIn: parent
                        text: parent.modelData
                        font.pixelSize: Theme.fontCaption
                        color: parent.selected ? Theme.primary : Theme.textSecondary
                    }
                    MouseArea {
                        id: scopeArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.chooseScope(parent.only)
                    }
                }
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: root.historySyncing ? "正在同步，结果可能不完整"
                    : (root.query.length > 0 ? root.resultCount + " 条结果" : "搜索本机已同步的消息")
                font.pixelSize: Theme.fontCaption
                color: Theme.textHint
            }
        }

        Rectangle {
            id: divider
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: scopeRow.bottom
            anchors.leftMargin: 20
            anchors.rightMargin: 20
            anchors.topMargin: 10
            height: 1
            color: Theme.line
        }

        Text {
            anchors.centerIn: resultList
            visible: root.query.length === 0
            text: "输入关键词搜索消息"
            font.pixelSize: Theme.fontSmall
            color: Theme.textHint
        }
        Text {
            anchors.centerIn: resultList
            visible: root.query.length > 0 && root.resultCount === 0
            text: root.searching ? "正在搜索…" : (root.historySyncing
                ? "正在同步聊天记录…" : "本机记录中没有找到相关消息")
            font.pixelSize: Theme.fontSmall
            color: Theme.textHint
        }

        MessageListView {
            id: resultList
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: divider.bottom
            anchors.bottom: parent.bottom
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            anchors.topMargin: 8
            anchors.bottomMargin: 12
            spacing: 2
            model: root.controller ? root.controller.messageSearchResults : []
            visible: count > 0
            activeFocusOnTab: true
            keyNavigationEnabled: true
            onActiveFocusChanged: if (activeFocus && currentIndex < 0 && count > 0) currentIndex = 0
            Keys.onReturnPressed: if (currentItem) root.openResult(currentItem.modelData)
            ScrollBar.vertical: ScrollBar { width: 8 } // 右侧留 12px 给滚动条，行与时间都不被压住

            delegate: Rectangle {
                required property var modelData
                width: ListView.view.width - 12
                height: 66
                radius: 8
                color: rowArea.containsMouse || (resultList.activeFocus && ListView.isCurrentItem)
                    ? Theme.selected : "transparent"
                Accessible.role: Accessible.Button
                Accessible.name: modelData.threadTitle + "，" + modelData.snippet
                Accessible.onPressAction: root.openResult(modelData)

                Column {
                    anchors.left: parent.left
                    anchors.leftMargin: 12
                    anchors.right: rowTime.left
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 5

                    Text {
                        width: parent.width
                        text: modelData.threadTitle
                        textFormat: Text.PlainText
                        font.pixelSize: Theme.fontSmall
                        font.weight: Font.Medium
                        color: Theme.textPrimary
                        elide: Text.ElideRight
                    }
                    Text {
                        width: parent.width
                        text: (modelData.isGroup ? modelData.senderName + "：" : "")
                              + modelData.snippet
                        textFormat: Text.PlainText
                        font.pixelSize: Theme.fontCaption
                        color: Theme.textSecondary
                        elide: Text.ElideRight
                    }
                }

                Text {
                    id: rowTime
                    anchors.right: parent.right
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    text: modelData.timeText
                    font.pixelSize: Theme.fontCaption
                    color: Theme.textHint
                }

                MouseArea {
                    id: rowArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.openResult(modelData)
                }
            }
        }
    }

    // 输入防抖：连续打字只查最后一次
    Timer {
        id: debounce
        interval: 220
        onTriggered: root.runSearch()
    }
}
