import QtQuick

ListView {
    clip: true
    flickableDirection: Flickable.VerticalFlick
    boundsBehavior: Flickable.StopAtBounds
    currentIndex: -1
    reuseItems: true
}
