import QtQuick
import QtCore
import QtQuick.Window
import YunJian

// Loader 按应用会话状态加载认证或聊天页。宿主窗口负责记尺寸、通知和中断遮罩。

// 窗口负责页面装载、窗口尺寸和会话中断提示。
// 认证页固定窄窗，聊天页给最小尺寸并尽量保留用户已拉大的窗口。
Window {
    id: window
    visible: false
    title: "云笺"
    color: shell.page === "chat" ? Theme.desk : Theme.panelBg

    // 三个认证页共享窗宽和内容高度，窗口按钮占用的高度另计。
    readonly property int authWidth: 384
    readonly property int authHeight: 520

    // 通知点击后要回到哪条会话；关闭到托盘时用 quitting 区分"隐藏"和"真退出"
    property int notifyThread: 0
    property int notifyKind: 1
    property int notifyPeer: 0
    property bool quitting: false
    property bool windowReady: false //窗口外框和初始几何都设置好以后才显示。
    // 上一个页面类型：登录→聊天、聊天→登录时用来判断是否需要重新居中
    property string lastPage: ""

    // 聊天窗口的尺寸与位置记在本机；认证页尺寸固定，不参与记忆
    Settings {
        id: windowPrefs
        category: "Window"
        property int chatWidth: 1120
        property int chatHeight: 760
        property int chatX: -1
        property int chatY: -1
        // 布局偏好初始化后，使用用户保存的尺寸和位置。
        property int layoutVersion: 0
    }
    Timer {
        id: windowSaver
        interval: 400
        onTriggered: window.saveGeometry()
    }
    function saveGeometry() {
        // 只记住正常显示的聊天窗口几何，登录页的小尺寸不写进聊天偏好。
        if (shell.page !== "chat" || visibility !== Window.Windowed)
            return
        windowPrefs.chatWidth = width
        windowPrefs.chatHeight = height
        windowPrefs.chatX = x
        windowPrefs.chatY = y
    }
    onWidthChanged: if (shell.page === "chat" && visible) windowSaver.restart()
    onHeightChanged: if (shell.page === "chat" && visible) windowSaver.restart()
    onXChanged: if (shell.page === "chat" && visible) windowSaver.restart()
    onYChanged: if (shell.page === "chat" && visible) windowSaver.restart()

    onClosing: (close) => {
        saveGeometry()
        // 普通关闭可以把聊天窗收回托盘，退出进程另由应用退出流程处理。
        if (!quitting && tray.available && shell.page === "chat") {
            close.accepted = false
            window.hide()
        }
    }

    ShellBridge { id: shell }

    // 系统托盘：QtWidgets 只作为平台集成层（QSystemTrayIcon/QMenu），
    // QML/Quick 仍是唯一 UI 层，不创建任何 QWidget 页面
    TrayController {
        id: tray
        tooltip: shell.unreadTotal > 0
            ? "云笺 · " + shell.unreadTotal + " 条未读" : "云笺"

        onOpenRequested: {
            window.show() // 从托盘恢复窗口后，把焦点切回前台。
            window.raise()
            window.requestActivate()
        }
        onQuitRequested: {
            window.quitting = true
            tray.hide()
            Qt.quit() // 请求退出事件循环。
        }
        onMessageClicked: {
            window.show() // 先唤起窗口，再导航到桌面通知携带的会话。
            window.raise()
            window.requestActivate()
            if (loader.item && loader.item.chatBridge && notifyThread > 0)
                loader.item.chatBridge.openThread(notifyThread, notifyKind, notifyPeer)
        }
    }

    // 新消息只在窗口不在前台时弹系统通知；点击后回到对应会话
    Connections {
        target: shell
        function onMessageArrived(title, body, threadId, threadType, peerUid) {
            // 记录这条通知的目标会话，然后按应用当前前后台状态决定是否通知。
            notifyThread = threadId
            notifyKind = threadType
            notifyPeer = peerUid
            if (!window.active && tray.available)
                tray.showMessage(title, body, 6000)
        }
    }

    // 关闭到托盘后，从 Dock/任务栏重新激活要能把窗口带回来
    Connections {
        target: Qt.application
        function onStateChanged() {
            if (window.windowReady && Qt.application.state === Qt.ApplicationActive && !window.visible)
                window.show()
        }
    }

    function pageFile(name) {
        // 将应用外壳的页面标识对应到 Loader 加载的页面文件。
        if (name === "chat") return "ChatWindow.qml"
        if (name === "register") return "Register.qml"
        if (name === "reset") return "Reset.qml"
        return "Login.qml"
    }
    function showPage(name) {
        // 切页前解除固定尺寸，让聊天页恢复用户保存的窗口大小。
        maximumWidth = 16777215
        maximumHeight = 16777215
        const areaX = Screen.availableX || 0
        const areaY = Screen.availableY || 0
        const areaW = Screen.availableWidth > 0 ? Screen.availableWidth : Screen.width
        const areaH = Screen.availableHeight > 0 ? Screen.availableHeight : Screen.height
        const limitW = Math.max(window.authWidth, areaW - 16)
        const limitH = Math.max(480, areaH - 16)
        const enteringChat = name === "chat" && lastPage !== "chat"
        if (name === "chat") {
            minimumWidth = Math.min(700, limitW)
            minimumHeight = Math.min(620, limitH)
            // 尺寸取上次退出时的值，并夹在最小尺寸与屏幕可用区之间
            width = Math.min(Math.max(windowPrefs.chatWidth, minimumWidth), limitW)
            height = Math.min(Math.max(windowPrefs.chatHeight, minimumHeight), limitH)
            // 从认证页进入聊天时恢复上次位置，没有合适的位置就居中；
            // 已经是聊天页时保留用户自己拉过的位置，但不能跑到屏幕外
            if (enteringChat) {
                const sx = windowPrefs.chatX
                const sy = windowPrefs.chatY
                // 贴到屏幕左上角的旧位置不算“用户选择的窗口位置”，改为居中
                const restored = sx >= areaX + 12 && sy >= areaY + 12
                    && sx + width <= areaX + areaW && sy + height <= areaY + areaH
                x = restored ? sx : areaX + Math.max(8, (areaW - width) / 2)
                y = restored ? sy : areaY + Math.max(8, (areaH - height) / 2)
            } else {
                if (x < areaX || x + width > areaX + areaW)
                    x = areaX + Math.max(8, (areaW - width) / 2)
                if (y < areaY || y + height > areaY + areaH)
                    y = areaY + Math.max(8, (areaH - height) / 2)
            }
        } else {
            // 登录、注册、找回共用同一个窗口尺寸；三页之间切换不再重新居中，
            // 否则多显示器下会被“居中”到另一块屏
            if (visibility === Window.Maximized || visibility === Window.FullScreen)
                showNormal()
            const pageH = Math.min(window.authHeight + chrome.contentInset, limitH)
            const enteringAuth = lastPage === "" || lastPage === "chat"
            minimumWidth = window.authWidth
            minimumHeight = pageH
            maximumWidth = window.authWidth
            maximumHeight = pageH
            width = window.authWidth
            height = pageH
            if (enteringAuth) {
                x = areaX + Math.max(0, (areaW - width) / 2)
                y = areaY + Math.max(0, (areaH - height) / 2)
            }
        }
        // 认证页之间淡入淡出；进出聊天页不淡，避免整窗闪一下底色
        const fadePage = name !== "chat" && lastPage !== "" && lastPage !== "chat"
        lastPage = name
        loader.opacity = fadePage ? 0 : 1
        if (name === "chat") {
            loader.setSource(pageFile(name), { nativeButtonsInSidebar: chrome.installed && chrome.mac })
        } else {
            loader.setSource(pageFile(name))
        }
        if (fadePage)
            pageFade.restart()
    }
    // 系统外观由平台上报，Unknown 视为浅色；是否采纳由 Theme 的跟随开关决定
    function syncSystemScheme() {
        // 把操作系统深浅色偏好传给应用主题。
        Theme.systemDark = Qt.styleHints.colorScheme === Qt.ColorScheme.Dark
    }
    Connections {
        target: Qt.styleHints
        function onColorSchemeChanged() { window.syncSystemScheme() }
    }

    Component.onCompleted: {
        syncSystemScheme()
        // 布局偏好的版本号未同步时，使用当前默认几何。
        if (windowPrefs.layoutVersion < 4) {
            windowPrefs.chatWidth = 1120
            windowPrefs.chatHeight = 760
            windowPrefs.chatX = -1
            windowPrefs.chatY = -1
            windowPrefs.layoutVersion = 4
        }
        chrome.install()
        showPage(shell.page)
        windowReady = true
        show()
    }

    WindowHeader {
        id: chrome
        host: window
        workspace: shell.page === "chat"
        workspaceView: workspace ? loader.item : null
        appearanceAction: appearanceButton
        dragBlocked: shell.notice.length > 0
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        z: 110
    }
    Connections {
        target: shell
        function onAccountClosed() {
            // 退出聊天之前先结束模态确认框，避免遮罩残留到登录窗。
            if (loader.item && loader.item.closeAccountDialog)
                loader.item.closeAccountDialog()
            AuthDraft.user = ""
            AuthDraft.email = ""
            AuthDraft.clearPassword()
            AuthDraft.notice = "账号已注销"
        }
        function onPageChanged() {
            // 已进入聊天：密码草稿和回执都不再需要，避免退出登录后又被带回登录框
            if (shell.page === "chat") {
                AuthDraft.clearPassword()
                AuthDraft.clearNotice()
            }
            window.showPage(shell.page)
        }
    }

    // 普通断线时先给一条非阻塞的重连横条：缓存消息还能看，不强行弹回登录页
    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        width: Theme.macosSidebarWidth
        height: reconnectBar.height
        visible: reconnectBar.visible && chrome.installed && chrome.mac && chrome.workspace
        color: Theme.spine // 重连条只在内容区出现，左上原生按钮仍落在书脊色上。
        z: 49
    }

    Rectangle {
        id: reconnectBar
        anchors.top: parent.top
        anchors.topMargin: chrome.contentInset
        anchors.left: parent.left
        anchors.leftMargin: chrome.installed && chrome.mac && chrome.workspace ? Theme.macosSidebarWidth : 0
        anchors.right: parent.right
        height: visible ? 32 : 0
        visible: shell.reconnecting
        color: Theme.panelAlt
        z: 50
        Rectangle {
            anchors.bottom: parent.bottom
            width: parent.width
            height: 1
            color: Theme.line
        }
        Row {
            anchors.centerIn: parent
            spacing: 8
            AppIcon {
                name: "reset"
                size: 14
                color: Theme.accent
            }
            Text {
                text: shell.reconnectText
                color: Theme.accent
                font.pixelSize: Theme.fontSmall
                elide: Text.ElideRight
            }
        }
    }

    NumberAnimation {
        id: pageFade
        target: loader
        property: "opacity"
        from: 0
        to: 1
        duration: 180
        easing.type: Easing.OutCubic
    }

    Loader {
        id: loader
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.top: reconnectBar.bottom
        enabled: shell.notice.length === 0
    }
    Rectangle {
        id: appearanceButton
        readonly property int edgeInset: 14
        anchors.right: parent.right
        anchors.top: parent.top
        // 上边距和右边距一致。Windows 从标题栏下缘起算，避开关闭按钮。
        anchors.rightMargin: edgeInset
        anchors.topMargin: edgeInset + (chrome.mac ? 0 : chrome.contentInset)
        width: height
        height: 34
        radius: height / 2
        visible: shell.page !== "chat"
        enabled: shell.notice.length === 0
        color: modeArea.containsMouse || activeFocus ? Theme.panelAlt : "transparent"
        activeFocusOnTab: visible
        Accessible.role: Accessible.Button
        Accessible.name: Theme.dark ? "切换到浅色" : "切换到深色"
        Accessible.onPressAction: Theme.toggleMode()
        Keys.onReturnPressed: Theme.toggleMode()
        Keys.onSpacePressed: Theme.toggleMode()
        AppIcon {
            anchors.centerIn: parent
            name: Theme.dark ? "sun" : "moon"
            color: Theme.ink
            size: 19
        }
        MouseArea {
            id: modeArea
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: Theme.toggleMode() // 一键切换：点了就换，跟随系统的三选一留在设置页
        }
        AppToolTip {
            text: appearanceButton.Accessible.name
            hovered: modeArea.containsMouse
        }
    }

    // 掉线提示覆盖整个窗口，点「返回登录」才真正切页
    FocusScope {
        anchors.fill: parent
        visible: shell.notice.length > 0
        focus: visible
        z: 100
        Rectangle {
            anchors.fill: parent
            color: Theme.overlay
        }
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            onWheel: (wheel) => { wheel.accepted = true }
        }
        Rectangle {
            anchors.centerIn: parent
            width: 352
            height: content.height + 56
            color: Theme.panelBg
            radius: Theme.dialogRadius
            border.color: Theme.line
            MouseArea { anchors.fill: parent }
            Column {
                id: content
                x: 28
                y: 28
                width: parent.width - 56
                spacing: 16
                AppIcon {
                    name: "mail"
                    size: 28
                    color: Theme.stamp
                }
                Text {
                    text: "连接断开了"
                    font.pixelSize: Theme.fontTitle
                    font.weight: Font.DemiBold
                    color: Theme.textPrimary
                }
                Text {
                    width: parent.width
                    text: shell.notice
                    font.pixelSize: Theme.fontBody
                    color: Theme.textSecondary
                    wrapMode: Text.WordWrap
                }
                AppButton {
                    width: parent.width
                    text: "返回登录"
                    iconName: "arrowRight"
                    onClicked: shell.dismissNotice()
                }
            }
        }
    }
}
