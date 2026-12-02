import QtQuick
import QtQuick.Controls
import YunJian

// 信纸承载来信正文和署名。窗口较矮时正文可以单独滚动，关闭按钮始终可见。

Popup {
    id: root

    anchors.centerIn: parent
    modal: true
    focus: true
    width: parent ? Math.max(1, Math.min(460, parent.width - 32)) : 460
    height: parent ? Math.min(preferredHeight, Math.max(1, parent.height - 32)) : preferredHeight
    padding: width < 380 ? 16 : 24
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    Overlay.modal: Rectangle { color: Theme.overlay }

    readonly property real preferredHeight: topPadding + masthead.height + sheet.implicitHeight
        + footer.height + 24 + bottomPadding

    onOpened: {
        readingArea.contentY = 0
        closeButton.forceActiveFocus()
    }

    background: Rectangle {
        radius: Theme.dialogRadius
        color: Theme.surfaceFloating
        border.color: Theme.line
    }

    contentItem: Item {
        Column {
            id: masthead
            width: parent.width
            spacing: 8

            Item {
                width: parent.width
                height: 32

                Row {
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 10

                    AppIcon {
                        anchors.verticalCenter: parent.verticalCenter
                        name: "brand"
                        size: 24
                        color: Theme.primary
                    }
                    Text {
                        id: appName
                        text: "云笺"
                        color: Theme.textPrimary
                        font.pixelSize: Theme.fontDisplay
                        font.weight: Font.DemiBold
                    }
                    Text {
                        anchors.baseline: appName.baseline
                        text: "版本 " + Qt.application.version
                        color: Theme.textHint
                        font.pixelSize: Theme.fontCaption
                    }
                }

                ToolIcon {
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    kind: "close"
                    label: "关闭关于云笺"
                    usable: true
                    onClicked: root.close()
                }
            }

            PostmarkDivider { text: "作者的话" }
        }

        Flickable {
            id: readingArea
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: masthead.bottom
            anchors.topMargin: 10
            anchors.bottom: footer.top
            anchors.bottomMargin: 14
            contentWidth: width
            contentHeight: sheet.height
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            ScrollBar.vertical: AppScrollBar {}

            Rectangle {
                id: sheet
                width: readingArea.width
                height: implicitHeight
                implicitHeight: signature.y + signature.height + 18
                radius: Theme.panelRadius
                color: Theme.dark ? Theme.sheet : Theme.paper
                border.color: Theme.dark ? Theme.line : Theme.paperFold

                Repeater {
                    model: letter.lineCount
                    Rectangle {
                        required property int index
                        anchors.left: letter.left
                        anchors.right: letter.right
                        y: Math.round(letter.y + letter.baselineOffset + index * letter.lineHeight + 2)
                        height: 1
                        color: Theme.ruleLine
                    }
                }

                Rectangle {
                    anchors.left: letter.left
                    anchors.right: letter.right
                    y: Math.round(signature.y + author.y + author.baselineOffset + 2)
                    height: 1
                    color: Theme.ruleLine
                }

                Text {
                    id: letter
                    x: 20
                    y: 19
                    width: parent.width - 2 * x
                    text: "打开云笺的朋友：\n\n"
                        + "　　我做云笺，是想把日常里那些短短的对话照顾好。"
                        + "交一份文件，问一句「现在方便吗」，或者散会以后，把刚才没说完的话补上。\n"
                        + "　　希望你回到这里，能找到之前说过的话，也能接着写那条还没发出去的消息。"
                        + "谢谢你拨一点时间来用云笺。\n\n"
                        + "祝好！"
                    textFormat: Text.PlainText
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fontBody
                    lineHeightMode: Text.FixedHeight
                    lineHeight: 25
                    wrapMode: Text.Wrap
                }

                Row {
                    id: signature
                    anchors.top: letter.bottom
                    anchors.right: letter.right
                    spacing: 10

                    Text {
                        id: author
                        anchors.verticalCenter: parent.verticalCenter
                        text: "西故"
                        color: Theme.textPrimary
                        font.pixelSize: Theme.fontBody
                    }
                    EnvelopeSeal {
                        width: 32
                        height: width
                    }
                }
            }
        }

        Item {
            id: footer
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: closeButton.height

            AppButton {
                id: closeButton
                anchors.right: parent.right
                width: 80
                height: 40
                text: "关闭"
                variant: "secondary"
                onClicked: root.close()
            }
        }
    }
}
