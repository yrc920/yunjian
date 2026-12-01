import QtQuick
import YunJian

Rectangle {
    id: seal

    implicitWidth: 20
    implicitHeight: implicitWidth
    radius: width / 2
    rotation: 8
    color: Theme.stamp

    AppIcon {
        anchors.centerIn: parent
        name: "brand"
        size: Math.round(seal.width * 13 / 20)
        color: Theme.primaryText
    }
}
