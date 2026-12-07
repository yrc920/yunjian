import QtQuick
import QtQuick.Controls
import QtQuick.Window
import YunJian

// Windows 的书脊色延伸到窗口按钮。macOS 的原生按钮和可拖动区域嵌在页面里。
Item {
    id: root

    required property Window host
    property bool workspace: false
    property bool installed: false
    property Item workspaceView: null
    property Item appearanceAction: null
    property bool dragBlocked: false
    readonly property bool mac: Qt.platform.os === "osx"
    readonly property bool windows: Qt.platform.os === "windows"
    readonly property int barHeight: 36
    readonly property int contentInset: installed && !(mac && workspace) ? barHeight : 0
    readonly property bool maximized: host.visibility === Window.Maximized
    readonly property color foreground: workspace ? Theme.spineText : Theme.textSecondary

    height: barHeight
    visible: installed

    function install() {
        installed = WindowChrome.setup(host, dragArea, nativeButtons,
                                       minimizeButton, maximizeButton, closeButton)
        syncTheme()
    }

    function syncTheme() {
        if (installed && windows)
            WindowChrome.setDark(host, Theme.dark)
    }

    Connections {
        target: Theme
        function onDarkChanged() { root.syncTheme() }
    }

    Rectangle {
        anchors.fill: parent
        visible: root.windows
        color: root.workspace ? Theme.spine : Theme.panelBg
    }

    Item {
        id: dragArea
        width: root.width
        height: root.mac && root.workspace ? root.host.height : root.height
        containmentMask: QtObject {
            // QWindowKit 用同一个命中区域处理拖动与双击。Mac 只交给它页面的空白处。
            function contains(point: point): bool {
                if (point.x < 0 || point.y < 0 || point.x >= dragArea.width || point.y >= dragArea.height)
                    return false
                if (!root.mac)
                    return true
                const inNativeButtons = dragArea.mapToItem(nativeButtons, point.x, point.y)
                if (root.dragBlocked || nativeButtons.contains(inNativeButtons))
                    return false
                if (root.workspaceView) {
                    const local = dragArea.mapToItem(root.workspaceView, point.x, point.y)
                    return root.workspaceView.isWindowDragPoint(local)
                }
                const action = root.appearanceAction
                if (!action || !action.visible)
                    return true
                return !action.contains(dragArea.mapToItem(action, point.x, point.y))
            }
        }
    }

    Item {
        id: nativeButtons
        objectName: "nativeWindowButtons"
        x: 2 // 给左上角的圆弧留一点空间，原生按钮组仍居中。
        width: Theme.macosSidebarWidth - x
        height: root.barHeight
    }

    Row {
        anchors.top: parent.top
        anchors.right: parent.right
        height: parent.height
        visible: root.windows

        CaptionButton {
            id: minimizeButton
            text: "最小化"
            glyph: "minus"
            foreground: root.foreground
            onClicked: root.host.showMinimized()
        }

        CaptionButton {
            id: maximizeButton
            text: root.maximized ? "还原窗口" : "最大化"
            glyph: root.maximized ? "windowRestore" : "windowMaximize"
            foreground: root.foreground
            enabled: root.workspace
            onClicked: {
                if (root.maximized)
                    root.host.showNormal()
                else
                    root.host.showMaximized()
            }
        }

        CaptionButton {
            id: closeButton
            text: "关闭窗口"
            glyph: "close"
            foreground: root.foreground
            destructive: true
            onClicked: root.host.close() // 仍由主窗口决定收回托盘还是退出。
        }
    }

    component CaptionButton: AbstractButton {
        id: control
        required property string glyph
        required property color foreground
        property bool destructive: false
        readonly property bool highlighted: hovered || pressed

        width: 46
        height: parent.height
        padding: 0
        hoverEnabled: true
        focusPolicy: Qt.StrongFocus
        Accessible.name: text

        background: Rectangle {
            color: !control.enabled || !control.highlighted ? "transparent"
                : control.destructive ? (control.pressed ? "#A5231A" : "#BE271C")
                : Qt.rgba(control.foreground.r, control.foreground.g, control.foreground.b,
                          control.pressed ? 0.22 : 0.13)
            border.width: control.visualFocus ? 1 : 0
            border.color: control.foreground
        }

        contentItem: Item {
            AppIcon {
                anchors.centerIn: parent
                name: control.glyph
                size: 16
                opacity: control.enabled ? 1 : 0.4
                color: control.destructive && control.highlighted ? "white" : control.foreground
            }
        }
    }
}
