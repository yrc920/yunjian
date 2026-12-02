import QtQuick
import QtQuick.Controls

// 用于群公告这类可以换行的字段。焦点样式与 AppInput 一致，文字在输入区内滚动。
// 超限时显示提示，是否允许保存由调用页判断。
Rectangle {
    id: root
    property alias text: area.text
    property string placeholder: ""
    property int maxLength: 200
    readonly property bool overLimit: area.length > maxLength
    readonly property bool inputFocused: area.activeFocus
    signal textEdited()

    implicitHeight: 108
    radius: Theme.controlRadius
    color: Theme.fieldBg
    border.width: 1
    border.color: overLimit ? Theme.danger
                : area.activeFocus ? Theme.focusRing : Theme.fieldBorder
    Behavior on border.color { ColorAnimation { duration: 130 } }

    function forceInputFocus() {
        area.forceActiveFocus()
    }

    ScrollView {
        anchors.fill: parent
        anchors.margins: 8
        anchors.bottomMargin: 24
        clip: true
        ScrollBar.vertical.policy: ScrollBar.AsNeeded

        TextArea {
            id: area
            placeholderText: root.placeholder
            placeholderTextColor: Theme.textHint
            color: Theme.textPrimary
            font.pixelSize: Theme.fontBody
            wrapMode: TextArea.Wrap
            selectByMouse: true
            background: null
            onTextChanged: root.textEdited()
        }
    }

    Text {
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 6
        visible: root.inputFocused || root.overLimit
        text: area.length + "/" + root.maxLength
        color: root.overLimit ? Theme.danger : Theme.textHint
        font.pixelSize: Theme.fontCaption
    }
}
