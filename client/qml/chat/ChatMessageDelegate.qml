import QtQuick
import YunJian

// 委托负责消息分组、日期和角色样式；真实消息位置仍由时间线管理。

Item {
    id: messageRow
    required property var model
    readonly property double anchorMessageId: model.messageId
    property double unreadDividerId: 0
    property double highlightMessageId: 0
    property bool selecting: false
    property bool selected: false
    readonly property bool showDivider: model.messageId > 0 && model.messageId === unreadDividerId
    readonly property bool firstInGroup: model.startsGroup || showDivider

    signal restoreRequested(string text)
    signal retryRequested()
    signal recordRequested(string text)
    signal imageRequested()
    signal textMenuRequested(point position)
    signal mediaMenuRequested(point position)
    signal resourceActionRequested(string action)
    signal selectionRequested()
    function recordField(text, key) {
        // 从合并转发快照读取指定显示字段，损坏数据走默认显示。
        try {
            const obj = JSON.parse(text)
            if (key === "count")
                return obj.count || (obj.items ? obj.items.length : 0)
            return obj[key] || ""
        } catch (e) {
            return key === "count" ? 0 : ""
        }
    }

    function recordLines(text) {
        // 从合并记录的快照整理卡片可见的预览行。
        try {
            const obj = JSON.parse(text)
            const items = obj.items || []
            const lines = []
            for (let i = 0; i < items.length && i < 3; ++i) {
                const item = items[i]
                const body = item.c || ""
                lines.push(item.n ? item.n + "：" + body : body)
            }
            return lines
        } catch (e) {
            return []
        }
    }
    width: ListView.view.width
    height: messageContent.height

    Column {
        id: messageContent
        width: parent.width
        spacing: 0

        // 时间条：与上一条间隔超过 5 分钟才出现，像信纸上的邮戳
        PostmarkDivider {
            width: parent.width
            height: model.timeText.length > 0 ? 30 : 0
            visible: height > 0
            text: model.timeText
        }

        // 进入会话时的未读起点：一条细线加一枚小标签，位置固定在这条消息上，
        // 后续新消息不会把它推走
        Item {
            width: parent.width
            height: opacity * 34
            opacity: messageRow.showDivider ? 1 : 0
            visible: opacity > 0
            Behavior on opacity { NumberAnimation { duration: 140 } }

            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width
                height: 1
                color: Theme.line
            }
            Rectangle {
                anchors.centerIn: parent
                width: dividerLabel.implicitWidth + 22
                height: 20
                radius: 10
                color: Theme.panelBg
                border.width: 1
                border.color: Theme.line
                Text {
                    id: dividerLabel
                    anchors.centerIn: parent
                    text: "上次读到这里"
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontCaption
                }
            }
        }

        // 撤回：正文和资源都不再显示，只留一行提示；两侧措辞不同，
        // 自己撤回的文本还可以一键填回输入框重新编辑
        Item {
            width: parent.width
            height: model.recalled ? 34 : 0
            visible: model.recalled
            Row {
                anchors.centerIn: parent
                spacing: 8
                Text {
                    text: model.isSelf ? "你撤回了一条消息"
                                       : "「" + model.name + "」撤回了一条消息"
                    textFormat: Text.PlainText
                    color: Theme.textHint
                    font.pixelSize: Theme.fontCaption
                }
                AppLink {
                    visible: model.recallText.length > 0
                    text: "重新编辑"
                    font.pixelSize: Theme.fontCaption
                    onClicked: messageRow.restoreRequested(model.recallText)
                }
            }
        }

        // 群系统消息：居中灰字，不画头像与气泡，和前后的聊天内容区分开
        Item {
            width: parent.width
            height: model.isSystem ? 30 : 0
            visible: model.isSystem
            Rectangle {
                anchors.centerIn: parent
                width: systemLabel.implicitWidth + 20
                height: 22
                radius: 11
                color: Theme.panelAlt
                Text {
                    id: systemLabel
                    anchors.centerIn: parent
                    text: model.text
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontCaption
                }
            }
        }

        Loader {
            id: loader
            width: parent.width
            active: !model.recalled && !model.isSystem
            visible: active
            sourceComponent: (model.msgType === 2 || model.msgType === 3)
                ? mediaComponent : bubbleComponent
        }
    }

    Component {
        id: bubbleComponent
        ChatBubble {
            width: messageRow.width
            text: model.text
            isSelf: model.isSelf
            isImage: model.isImage
            avatar: model.avatar
            name: model.name
            showAvatar: messageRow.firstInGroup
            senderName: messageRow.firstInGroup && model.showSender ? model.senderName : ""
            imageSource: model.imageSource
            imageWidth: model.imageWidth
            imageHeight: model.imageHeight
            status: model.status
            statusText: model.statusText
            retryable: model.canRetry
            mentioned: model.mentioned
            highlighted: messageRow.highlightMessageId > 0
                && model.messageId === messageRow.highlightMessageId
            onRetryRequested: messageRow.retryRequested()
            transferProgress: model.transferProgress
            mergeRecord: model.msgType === 7
            recordTitle: model.msgType === 7 ? messageRow.recordField(model.text, "title") : ""
            recordCount: model.msgType === 7 ? messageRow.recordField(model.text, "count") : 0
            recordLines: model.msgType === 7 ? messageRow.recordLines(model.text) : []
            onRecordClicked: messageRow.recordRequested(model.text)
            onImageClicked: messageRow.imageRequested()
            onContextRequested: (x, y) => messageRow.textMenuRequested(mapToItem(messageRow, x, y))
        }
    }

    Component {
        id: mediaComponent
        MediaBubble {
            width: messageRow.width
            avatar: model.avatar
            name: model.name
            showAvatar: messageRow.firstInGroup
            senderName: messageRow.firstInGroup && model.showSender ? model.senderName : ""
            isSelf: model.isSelf
            msgType: model.msgType
            status: model.status
            fileName: model.fileName
            fileSize: model.fileSize
            thumbSource: model.imageSource
            transferState: model.transferState
            transferProgress: model.transferProgress
            onActionRequested: (action) => messageRow.resourceActionRequested(action)
            onContextRequested: (x, y) => messageRow.mediaMenuRequested(mapToItem(messageRow, x, y))
        }
    }

    // 多选态覆盖整行：点任意位置切换选中，左侧圆形勾选给明确反馈
    Item {
        id: selectOverlay
        anchors.fill: parent
        visible: messageRow.selecting
        z: 40

        Rectangle {
            anchors.fill: parent
            color: messageRow.selected ? Theme.selected : "transparent"
            opacity: messageRow.selected ? 0.55 : 0
        }
        Rectangle {
            x: 2
            anchors.verticalCenter: parent.verticalCenter
            width: 20
            height: 20
            radius: 10
            color: messageRow.selected ? Theme.primary : Theme.panelBg
            border.width: 1
            border.color: messageRow.selected ? Theme.primary : Theme.line
            Text {
                anchors.centerIn: parent
                visible: messageRow.selected
                text: "✓"
                color: Theme.primaryText
                font.pixelSize: Theme.fontSmall
                font.bold: true
            }
        }
        MouseArea {
            anchors.fill: parent
            onClicked: messageRow.selectionRequested()
        }
    }
}
