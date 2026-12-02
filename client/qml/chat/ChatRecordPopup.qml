import QtQuick
import QtQuick.Controls
import YunJian

// 合并转发的内容是固定快照，在这里查看不会改变原会话的消息窗口和游标。

Popup {
    id: recordPopup
    property var record: null
    signal closeRequested()

    anchors.centerIn: parent
    modal: true
    focus: true
    width: Math.min(460, parent ? parent.width - 48 : 460)
    height: Math.min(540, 132 + recordColumn.height)
    padding: 0
    visible: recordPopup.record !== null // 只有已解析的快照才打开查看窗，关闭后原会话的位置不变。
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    Overlay.modal: Rectangle { color: Theme.overlay }
    background: Rectangle {
        radius: 12
        color: Theme.panelBg
        border.width: 1
        border.color: Theme.line
    }

    Item {
        anchors.fill: parent
        anchors.margins: 16

        Item {
            id: recordHeader
            width: parent.width
            height: 22
            AppIcon {
                x: 0
                y: (recordHeader.height - height) / 2
                name: "chat"
                size: 15
                color: Theme.primary
            }
            Text {
                x: 21
                width: recordHeader.width - 58
                height: recordHeader.height
                verticalAlignment: Text.AlignVCenter
                text: recordPopup.record ? (recordPopup.record.title || "聊天记录") : ""
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.pixelSize: Theme.fontTitle
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            Text {
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                text: recordPopup.record ? (recordPopup.record.items.length + " 条") : ""
                color: Theme.textSecondary
                font.pixelSize: Theme.fontCaption
            }
        }

        Rectangle {
            id: recordRule
            anchors.top: recordHeader.bottom
            anchors.topMargin: 8
            width: parent.width
            height: 1
            color: Theme.line
        }

        Flickable {
            anchors.top: recordRule.bottom
            anchors.topMargin: 10
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: recordClose.top
            anchors.bottomMargin: 12
            clip: true
            contentWidth: width
            contentHeight: recordColumn.height
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            Column {
                id: recordColumn
                width: parent.width
                spacing: 14

                Repeater {
                    model: recordPopup.record ? recordPopup.record.items : []
                    delegate: Column {
                        width: recordColumn.width
                        spacing: 3

                        Item {
                            width: parent.width
                            height: 16

                            Text {
                                anchors.left: parent.left
                                anchors.verticalCenter: parent.verticalCenter
                                width: parent.width - 90
                                text: modelData.n || ""
                                textFormat: Text.PlainText
                                color: Theme.primary
                                font.pixelSize: Theme.fontCaption
                                elide: Text.ElideRight
                            }
                            Text {
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                text: Qt.formatDateTime(
                                    new Date((modelData.t || 0) * 1000), "MM-dd hh:mm")
                                color: Theme.textHint
                                font.pixelSize: Theme.fontCaption
                            }
                        }
                        Text {
                            width: parent.width
                            text: modelData.c || ""
                            textFormat: Text.PlainText
                            color: Theme.textPrimary
                            font.pixelSize: Theme.fontBody
                            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                        }
                    }
                }
            }
        }

        AppButton {
            id: recordClose
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 34
            variant: "secondary"
            text: "关闭"
            onClicked: recordPopup.closeRequested()
        }
    }

    onClosed: Qt.callLater(recordPopup.closeRequested)
}
