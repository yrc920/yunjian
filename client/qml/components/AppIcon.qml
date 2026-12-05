import QtQuick

// 从应用自带图标集合绘制指定图形，颜色和大小由使用位置决定。

// 共用 24 单位画布与圆头线条，在任意缩放和主题下保持一致。
Canvas {
    id: root
    property string name: ""
    property color color: Theme.textPrimary
    property real size: 20
    implicitWidth: size
    implicitHeight: size
    antialiasing: true
    onNameChanged: requestPaint()
    onColorChanged: requestPaint()
    onWidthChanged: requestPaint()
    onHeightChanged: requestPaint()

    onPaint: {
        const c = getContext("2d")
        c.reset()
        c.scale(width / 24, height / 24)
        c.strokeStyle = root.color
        c.fillStyle = root.color
        c.lineWidth = 1.65
        c.lineCap = "round"
        c.lineJoin = "round"
        function line(x1, y1, x2, y2) {
            // 按给定两个坐标绘制一段线。
            c.beginPath(); c.moveTo(x1, y1); c.lineTo(x2, y2); c.stroke()
        }
        function circle(x, y, r) {
            // 先建立圆形轮廓，再按当前线条样式描边。
            c.beginPath(); c.arc(x, y, r, 0, Math.PI * 2); c.stroke()
        }
        function dot(x, y, r) {
            // 使用实心圆点，而不是只画圆的边界。
            c.beginPath(); c.arc(x, y, r, 0, Math.PI * 2); c.fill()
        }
        function poly(points, closed) {
            c.beginPath(); c.moveTo(points[0], points[1]) // 从第一个顶点开始连接后续路径点。
            for (let i = 2; i < points.length; i += 2) c.lineTo(points[i], points[i + 1])
            if (closed) c.closePath()
            c.stroke()
        }
        function rounded(x, y, w, h, r) {
            // 路径在每个角处用指定的半径过渡为圆角。
            c.moveTo(x + r, y); c.lineTo(x + w - r, y); c.quadraticCurveTo(x + w, y, x + w, y + r)
            c.lineTo(x + w, y + h - r); c.quadraticCurveTo(x + w, y + h, x + w - r, y + h)
            c.lineTo(x + r, y + h); c.quadraticCurveTo(x, y + h, x, y + h - r)
            c.lineTo(x, y + r); c.quadraticCurveTo(x, y, x + r, y)
        }
        switch (name) {
        case "brand":
            c.scale(24 / 88, 24 / 88); c.translate(-19, -24)
            c.beginPath(); c.moveTo(44, 31); c.lineTo(84, 31)
            c.bezierCurveTo(95, 31, 102, 38, 102, 49); c.lineTo(102, 71)
            c.bezierCurveTo(102, 82, 95, 89, 84, 89); c.lineTo(54, 89)
            c.lineTo(33, 104); c.lineTo(33, 87)
            c.bezierCurveTo(27, 84, 24, 78, 24, 71); c.lineTo(24, 49)
            c.bezierCurveTo(24, 38, 31, 31, 44, 31); c.closePath(); c.fill()
            c.globalCompositeOperation = "destination-out"; c.lineWidth = 7
            line(43, 52, 76, 52); line(43, 65, 65, 65); break
        case "chat":
            c.beginPath(); rounded(3, 4, 18, 14, 4); c.stroke()
            poly([7, 18, 7, 21, 12, 18], false)
            line(7, 9, 17, 9); line(7, 13, 13, 13); break
        case "contacts":
            c.beginPath(); rounded(5, 3, 15, 18, 2); c.stroke()
            line(3, 7, 6, 7); line(3, 12, 6, 12); line(3, 17, 6, 17)
            circle(12.5, 8.5, 2.3)
            c.beginPath(); c.arc(12.5, 16, 4, Math.PI, 0); c.stroke(); break
        case "search": circle(10.5, 10.5, 6.5); line(15.5, 15.5, 21, 21); break
        case "plus": line(12, 5, 12, 19); line(5, 12, 19, 12); break
        case "minus": line(5, 12, 19, 12); break
        case "windowMaximize": c.strokeRect(6, 6, 12, 12); break
        case "windowRestore":
            c.strokeRect(5, 9, 10, 10)
            c.beginPath(); c.moveTo(9, 9); c.lineTo(9, 5); c.lineTo(19, 5)
            c.lineTo(19, 15); c.lineTo(15, 15); c.stroke()
            break
        case "reset":
            c.beginPath(); c.arc(12, 12, 8, -Math.PI * .75, Math.PI * .9); c.stroke()
            poly([4, 3, 4, 8, 9, 8], false); break
        case "settings":
            line(3, 6, 10, 6); line(16, 6, 21, 6); circle(13, 6, 3)
            line(3, 18, 6, 18); line(12, 18, 21, 18); circle(9, 18, 3); break
        case "close": line(6, 6, 18, 18); line(18, 6, 6, 18); break
        case "back": poly([14, 5, 7, 12, 14, 19], false); break
        case "arrowRight": line(4, 12, 20, 12); poly([14, 6, 20, 12, 14, 18], false); break
        case "chevronRight": poly([9, 5, 16, 12, 9, 19], false); break
        case "chevronLeft": poly([15, 5, 8, 12, 15, 19], false); break
        case "chevronDown": poly([5, 9, 12, 16, 19, 9], false); break
        case "send": poly([3, 4, 21, 12, 3, 20, 6, 12, 3, 4], false); line(6, 12, 21, 12); break
        case "mail":
            c.beginPath(); rounded(3, 5, 18, 14, 2); c.stroke()
            poly([3, 6, 12, 13, 21, 6], false); break
        case "lock":
            c.beginPath(); rounded(5, 10, 14, 11, 2); c.stroke()
            c.beginPath(); c.arc(12, 9, 4, Math.PI, 0); c.stroke()
            line(8, 9, 8, 10); line(16, 9, 16, 10); line(12, 14, 12, 17); break
        case "user":
            circle(12, 7, 4)
            c.beginPath(); c.arc(12, 21, 8, Math.PI, 0); c.stroke(); break
        case "group":
            circle(9, 8.5, 3)
            c.beginPath(); c.arc(9, 19, 6, Math.PI, 0); c.stroke()
            circle(17, 10, 2.4)
            c.beginPath(); c.arc(17, 19.5, 4.4, Math.PI, 0); c.stroke(); break
        case "eye": case "eyeOff":
            c.beginPath(); c.moveTo(2, 12); c.bezierCurveTo(7, 3, 17, 3, 22, 12)
            c.bezierCurveTo(17, 21, 7, 21, 2, 12); c.stroke()
            circle(12, 12, 3)
            if (name === "eyeOff") line(4, 3, 20, 21)
            break
        case "moon":
            c.beginPath(); c.moveTo(18.5, 15.5)
            c.bezierCurveTo(11, 18, 5.5, 11.5, 9, 4)
            c.bezierCurveTo(-1, 8, 4, 23, 14, 20)
            c.bezierCurveTo(16.5, 19.5, 18, 18, 18.5, 15.5); c.closePath(); c.stroke()
            line(18, 3, 18, 7); line(16, 5, 20, 5); break
        case "sun":
            circle(12, 12, 4)
            for (let i = 0; i < 8; ++i) {
                const a = i * Math.PI / 4
                line(12 + 7 * Math.cos(a), 12 + 7 * Math.sin(a), 12 + 10 * Math.cos(a), 12 + 10 * Math.sin(a))
            }
            break
        case "emoji":
            circle(12, 12, 9); circle(8.5, 9, .5); circle(15.5, 9, .5)
            c.beginPath(); c.arc(12, 12, 4.8, .25, Math.PI - .25); c.stroke(); break
        case "folder":
            poly([3, 8, 3, 5, 9, 5, 12, 8, 21, 8, 19, 19, 3, 19, 3, 8, 21, 8], false); break
        case "image":
            c.beginPath(); rounded(3, 3, 18, 18, 2); c.stroke()
            circle(8, 8, 2); poly([4, 19, 11, 12, 15, 16, 18, 13, 21, 16], false); break
        case "check": poly([5, 12, 10, 17, 20, 6], false); break
        case "tag": poly([3, 3, 12, 3, 21, 12, 12, 21, 3, 12], true); circle(8, 8, 1.4); break
        case "phone":
            poly([6, 3, 10, 7, 7, 10, 14, 17, 17, 14, 21, 18, 18, 21], false)
            c.beginPath(); c.moveTo(18, 21); c.bezierCurveTo(9, 21, 3, 14, 3, 6); c.lineTo(6, 3); c.stroke(); break
        case "video":
            c.beginPath(); rounded(3, 6, 12, 12, 2); c.stroke()
            poly([15, 10, 21, 7, 21, 17, 15, 14], false); break
        case "play":
            c.beginPath(); c.moveTo(8, 5); c.lineTo(19, 12); c.lineTo(8, 19)
            c.closePath(); c.fill(); break
        case "pause":
            c.lineWidth = 3.2
            line(9, 6, 9, 18); line(15, 6, 15, 18); break
        case "download":
            line(12, 3, 12, 15)
            poly([7, 10, 12, 15, 17, 10], false)
            line(5, 20, 19, 20); break
        case "save":
            c.beginPath(); rounded(4, 4, 16, 16, 2); c.stroke()
            line(8, 4, 8, 10); line(8, 10, 16, 10); line(16, 10, 16, 4)
            line(8, 16, 16, 16); break
        case "file":
            c.beginPath(); rounded(5, 3, 14, 18, 2); c.stroke()
            line(9, 9, 16, 9); line(9, 13, 16, 13); line(9, 17, 13, 17); break
        case "open":
            c.beginPath(); rounded(4, 5, 15, 15, 2); c.stroke()
            line(11, 13, 20, 4); poly([15, 4, 20, 4, 20, 9], false); break
        case "edit":
            // 铅笔：宽笔杆 + 实心三角笔尖，去掉内长线，避免小尺寸下被读成回形针
            c.lineWidth = 1.7
            c.beginPath(); c.moveTo(8, 16); c.lineTo(15, 9); c.lineTo(19, 13)
            c.lineTo(12, 20); c.closePath(); c.stroke()
            c.beginPath(); c.moveTo(8, 16); c.lineTo(12, 20); c.lineTo(4.5, 21)
            c.closePath(); c.fill()
            line(15.5, 9.5, 18.5, 12.5); break
        case "camera":
            c.beginPath(); rounded(3, 7, 18, 13, 2); c.stroke()
            c.beginPath(); rounded(9, 4, 6, 4, 1); c.stroke()
            circle(12, 13, 4); break
        case "more":
            dot(5, 12, 1.5); dot(12, 12, 1.5); dot(19, 12, 1.5); break
        case "pin":
            line(12, 13, 12, 21)
            c.beginPath(); c.moveTo(7, 4); c.lineTo(17, 4); c.lineTo(15.5, 9)
            c.lineTo(18, 13); c.lineTo(6, 13); c.lineTo(8.5, 9); c.closePath(); c.stroke()
            break
        case "copy":
            c.beginPath(); rounded(4, 4, 11, 11, 2); c.stroke()
            c.beginPath(); rounded(9, 9, 11, 11, 2); c.stroke(); break
        case "forward":
            line(4, 12, 20, 12); poly([14, 6, 20, 12, 14, 18], false); break
        case "trash":
            line(4, 7, 20, 7); line(9, 4, 15, 4)
            line(9, 7, 9, 4); line(15, 7, 15, 4)
            c.beginPath(); c.moveTo(6, 7); c.lineTo(7, 20); c.lineTo(17, 20)
            c.lineTo(18, 7); c.stroke()
            line(10, 11, 10, 17); line(14, 11, 14, 17); break
        case "undo":
            c.beginPath(); c.arc(12, 12, 7, Math.PI * 0.35, Math.PI * 1.25, true); c.stroke()
            poly([4, 7, 4, 12, 9, 12], false); break
        case "cut":
            circle(6, 18, 2.2); circle(6, 6, 2.2)
            line(8, 7, 20, 19); line(8, 17, 20, 5); break
        case "paste":
            c.beginPath(); rounded(5, 5, 14, 16, 2); c.stroke()
            c.beginPath(); rounded(9, 2.5, 6, 4, 1); c.stroke()
            line(8, 11, 16, 11); line(8, 15, 13, 15); break
        case "bell":
            c.beginPath(); c.moveTo(6, 17); c.lineTo(18, 17); c.lineTo(16, 14)
            c.lineTo(16, 10); c.arc(12, 10, 4, Math.PI, 0); c.lineTo(8, 14); c.closePath(); c.stroke()
            line(12, 17, 12, 20); break
        case "logout":
            // 门框开在右侧，箭头指向门外
            c.beginPath(); c.moveTo(13, 4); c.lineTo(5, 4); c.lineTo(5, 20)
            c.lineTo(13, 20); c.stroke()
            line(10, 12, 20, 12); poly([15, 7, 20, 12, 15, 17], false); break
        case "bellOff":
            c.beginPath(); c.moveTo(6, 17); c.lineTo(18, 17); c.lineTo(16, 14)
            c.lineTo(16, 10); c.arc(12, 10, 4, Math.PI, 0); c.lineTo(8, 14); c.closePath(); c.stroke()
            line(12, 17, 12, 20); line(4, 4, 20, 20); break
        }
    }
}
