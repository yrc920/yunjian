import QtQuick

// 供布局插入固定留白，不在页面状态里保存额外值。

// 竖向留白。
// 必须显式给 width：Item 默认宽度为 0，而 Column/Row 这类 positioner
// 会跳过零宽元素，只写 height 的留白会被静默吃掉（不报错，只是不占位）。
Item {
    // 只把尺寸交给布局，本项不显示内容。
    property int gap: 8

    width: 1
    height: gap
}
