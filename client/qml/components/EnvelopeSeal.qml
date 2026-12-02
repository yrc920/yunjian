import QtQuick
import YunJian

// 火漆图案独立于背景。登录角色和作者信都可以在各自的尺寸下使用。

Rectangle {
    id: seal

    implicitWidth: 20
    implicitHeight: implicitWidth
    radius: width / 2 // 尺寸随上下文变化时仍保持同一个圆形印章。
    rotation: 8
    color: Theme.stamp

    AppIcon {
        anchors.centerIn: parent
        name: "brand"
        size: Math.round(seal.width * 13 / 20)
        color: Theme.primaryText
    }
}
