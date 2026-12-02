import QtQuick

// 聊天时间线和搜索结果用同一种纵向滚动约束，具体翻页和点击行为由调用方决定。

ListView {
    clip: true
    // 时间线与搜索结果都只接受竖向滚动，避免长正文带动横向视口。
    flickableDirection: Flickable.VerticalFlick
    boundsBehavior: Flickable.StopAtBounds
    currentIndex: -1
    reuseItems: true
}
