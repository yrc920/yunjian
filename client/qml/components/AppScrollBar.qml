import QtQuick
import QtQuick.Controls.Basic
import YunJian

ScrollBar {
    id: root
    policy: ScrollBar.AsNeeded
    padding: 2
    implicitWidth: 8
    contentItem: Rectangle {
        implicitWidth: 4
        radius: 2
        color: Theme.textHint
        opacity: root.size < 1 ? (root.active ? 0.8 : 0.5) : 0
    }
}
