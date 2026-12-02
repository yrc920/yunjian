import QtQuick
import QtQuick.Controls
import YunJian

// 密码用于确认注销。名下还有群时，弹层把用户带到相应群资料处理归属。

Popup {
    id: root
    objectName: "closeAccountDialog"
    property var controller
    property bool busy: false
    property string errorText: ""
    property var groups: []

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(432, parent ? parent.width - 32 : 432)
    height: Math.min(body.implicitHeight + heading.height + footer.height + 64,
                     parent ? parent.height - 32 : 420)
    padding: 18
    modal: true
    focus: true
    closePolicy: busy ? Popup.NoAutoClose : Popup.CloseOnEscape
    Overlay.modal: Rectangle { color: Theme.overlay }

    onOpened: {
        busy = false // 解除等待，让操作可以再次触发。
        errorText = ""
        groups = []
        passwordInput.text = ""
        scroll.contentY = 0
        passwordInput.forceInputFocus()
    }
    onClosed: passwordInput.text = ""

    function submit() {
        if (busy || !controller || passwordInput.composing || passwordInput.text.length === 0)
            return
        busy = true // 暂时禁用会发出同类请求的入口。
        errorText = ""
        groups = []
        controller.closeAccount(passwordInput.text)
        passwordInput.text = ""
    }

    Connections {
        target: root.controller
        function onAccountClosureFailed(error, ownedGroups) {
            if (!root.opened)
                return
            root.busy = false // 解除等待，让操作可以再次触发。
            root.groups = ownedGroups
            root.errorText = error === 1019
                ? "请先解散或转让这些群聊，再注销账号。"
                : error === 1009 ? "密码不正确，请重新输入。"
                : error === 1105 ? "尝试次数过多，请稍后再试。"
                : error === 1010 ? "登录已失效，请重新登录。"
                : "暂时无法注销，请稍后重试。"
            if (ownedGroups.length === 0)
                passwordInput.forceInputFocus()
        }
    }

    background: Rectangle {
        radius: Theme.dialogRadius
        color: Theme.surfaceFloating
        border.color: Theme.line
    }

    contentItem: Item {
        Text {
            id: heading
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            text: "注销账号"
            color: Theme.textPrimary
            font.pixelSize: Theme.fontTitle
            font.weight: Font.DemiBold
        }

        Flickable {
            id: scroll
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: heading.bottom
            anchors.bottom: footer.top
            anchors.topMargin: 12
            anchors.bottomMargin: 12
            contentWidth: width
            contentHeight: body.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            ScrollBar.vertical: AppScrollBar {}

            Column {
                id: body
                width: scroll.width - 10
                spacing: 10

                Text {
                    width: parent.width
                    text: "注销后会退出登录并清除本机账号数据。其他成员仍可查看他们的聊天记录。"
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontBody
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                }
                AppInput {
                    id: passwordInput
                    objectName: "closeAccountPassword"
                    width: parent.width
                    label: "当前密码"
                    labeled: true
                    password: true
                    enabled: !root.busy
                    onAccepted: root.submit()
                }
                Text {
                    width: parent.width
                    visible: text.length > 0
                    text: root.errorText
                    color: Theme.danger
                    font.pixelSize: Theme.fontSmall
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                }
                Repeater {
                    model: root.groups
                    AppButton {
                        width: body.width
                        text: modelData.name
                        variant: "secondary"
                        onClicked: {
                            root.close()
                            root.controller.openGroupInfoFor(modelData.thread_id)
                        }
                    }
                }
            }
        }

        Row {
            id: footer
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            spacing: 8
            AppButton {
                width: (footer.width - footer.spacing) / 2
                text: "取消"
                variant: "secondary"
                enabled: !root.busy
                onClicked: root.close()
            }
            AppButton {
                objectName: "confirmCloseAccount"
                width: (footer.width - footer.spacing) / 2
                text: root.busy ? "正在注销…" : "确认注销"
                variant: "danger"
                enabled: !root.busy && passwordInput.text.length > 0 && !passwordInput.composing
                onClicked: root.submit()
            }
        }
    }
}
