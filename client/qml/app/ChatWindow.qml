import QtQuick
import QtCore
import QtQuick.Controls
import YunJian

// 聊天、联系人和设置共用同一条导航与索引栏。这里随宽度重排入口和焦点，
// 当前会话、搜索词与业务动作继续由 ChatBridge 管理。
Item {
    id: root
    onEnabledChanged: if (!enabled) avatarEditor.dismiss()

    // 系统通知点击时由 Main.qml 调进来，避免再复制一份导航状态
    readonly property var chatBridge: bridge
    // 注销成功时先关闭个人资料区域的确认弹层。
    function closeAccountDialog() { userInfoPage.closeAccountConfirmation() }

    property bool nativeButtonsInSidebar: false
    readonly property int sidebarWidth: nativeButtonsInSidebar ? Theme.macosSidebarWidth : Theme.sidebarWidth

    function isWindowDragPoint(point: point): bool {
        if (modalOpen || localLookupActive || functionMenuOpen || bridge.addFriendOpen || point.y < 0)
            return false
        if (point.x < sidebarWidth)
            return navigation.isDragSpace(mapToItem(navigation, point.x, point.y))

        // 分隔条负责改变列表宽度，窗口拖动不能截走这块区域。
        const inContent = mapToItem(contentPane, point.x, point.y)
        if (Math.abs(inContent.x) <= 5)
            return false
        if (indexPanel.visible && inContent.x < 0)
            return listHeader.isDragSpace(mapToItem(listHeader, point.x, point.y))
        if (visiblePane === ChatBridge.ChatPage)
            return chatPage.isHeaderDragPoint(inContent)
        return point.y < 9 // 其它页面保留一条贴窗沿的空白，下面的页头仍可操作。
    }

    // 第二栏宽度可拖动：200–420，双击分隔条恢复 280；只在拖动结束时落盘
    property int indexWidth: Theme.indexWidth
    readonly property int minIndexWidth: 200
    // 列表最宽 420；窗口再宽也把空间留给正文，避免主次倒置
    readonly property int maxIndexWidth: Math.min(420,
        Math.max(minIndexWidth, width - sidebarWidth - 380))
    property QtObject layoutPrefs: Settings {
        category: "Layout"
        property int indexWidth: Theme.indexWidth
    }

    // 窄窗口把第二栏收成头像条：聊天、联系人、设置三处一致。
    // compactMode：-1 跟随窗口宽度，0 强制展开，1 强制收起。
    property int compactMode: -1
    // 拖分隔条时宽度直接跟着指针走：176 以下继续收到头像条，不再卡住等松手
    property bool indexDragging: false
    property int dragPanelWidth: 0
    property real indexDragStartX: 0
    property int indexDragStartWidth: 0
    property bool indexDragMoved: false
    property bool indexDragFromCompact: false
    readonly property bool compactIndex: indexDragging
        ? dragPanelWidth <= 176
        : (compactMode === 1 || (compactMode === -1 && width < 780))
    readonly property int indexPanelWidth: indexDragging
        ? dragPanelWidth
        : (compactIndex ? Theme.compactIndexWidth : Math.min(indexWidth, maxIndexWidth))

    // 只有点击把手/跨阈值才做宽度动画；拖动时 duration 为 0，保证跟手
    property bool indexAnimating: false
    property real indexPanelAnimatedWidth: indexPanelWidth
    Behavior on indexPanelAnimatedWidth {
        NumberAnimation {
            duration: root.indexAnimating ? 200 : 0
            easing.type: Easing.OutCubic
        }
    }
    Timer {
        id: indexAnimTimer
        interval: 240
        onTriggered: root.indexAnimating = false
    }
    function toggleIndex() {
        indexDragging = false
        root.indexAnimating = true
        // 宽窗展开后回到“跟随窗口”，之后再拉窄仍会自动收起；窄窗里展开则固定为展开
        compactMode = compactIndex ? (width < 780 ? 0 : -1) : 1
        indexAnimTimer.restart()
    }
    // 分隔条与把手共用一套拖动，头像条收起时也能直接拖开。
    function beginIndexDrag(sceneX) {
        indexDragStartX = sceneX // 记住拖动起点和当前栏宽，移动距离都从这两个初值计算。
        indexDragStartWidth = indexPanelWidth
        indexDragFromCompact = compactIndex
        dragPanelWidth = indexDragStartWidth
        indexDragMoved = false
        indexAnimating = false
        indexDragging = true
    }
    function updateIndexDrag(sceneX) {
        // 按起始宽度和鼠标位移得到目标宽度，再夹在允许范围内。
        if (!indexDragging)
            return
        const dx = sceneX - indexDragStartX
        if (Math.abs(dx) > 1)
            indexDragMoved = true
        dragPanelWidth = Math.round(Math.max(Theme.compactIndexWidth,
            Math.min(maxIndexWidth, indexDragStartWidth + dx)))
    }
    function endIndexDrag() {
        if (!indexDragging)
            return
        const finalWidth = dragPanelWidth
        // 从头像条拖出 24px 以上就当作“要展开”，松手补到最小列表宽度
        const grewOut = indexDragFromCompact && finalWidth >= indexDragStartWidth + 24
        const expanding = finalWidth > 176 || grewOut
        indexAnimating = true
        indexAnimTimer.restart()
        if (expanding) {
            compactMode = width < 780 ? 0 : -1
            indexWidth = Math.max(minIndexWidth, finalWidth)
            layoutPrefs.indexWidth = indexWidth
        } else {
            compactMode = 1
        }
        indexDragging = false
    }
    // 拖窗口跨过阈值时也给一次短动画；拖动分隔条时由指针直接决定宽度
    onCompactIndexChanged: {
        if (compactIndex) {
            root.closeFunctionMenu()
            tagFilterOpen = false
        }
        if (bridge.addFriendOpen || root.localLookupActive)
            Qt.callLater(root.restoreLookupFocus)
        if (root.indexDragging)
            return
        root.indexAnimating = true
        indexAnimTimer.restart()
    }


    property bool localLookupActive: false
    readonly property bool localLookupFloating: compactIndex && localLookupActive
    readonly property bool lookupForGroups: bridge.mode === ChatBridge.ContactMode && groupTab
    readonly property bool lookupAvailable: bridge.mode === ChatBridge.ChatMode
        || bridge.mode === ChatBridge.ContactMode
    readonly property int listSearchInset: 20
    readonly property real lookupLeft: sidebarWidth
        + (indexDragging ? indexPanelWidth : Theme.compactIndexWidth) + 10
    readonly property real lookupWidth: Math.max(1,
        Math.min(Theme.indexWidth - 2 * listSearchInset, width - lookupLeft - 14))

    function restoreLookupFocus() {
        // 搜索输入可能刚被搬到另一个容器，布局落定后把键盘焦点交回它。
        if (root.modalOpen || !root.lookupAvailable)
            return
        if (bridge.addFriendOpen && bridge.mode === ChatBridge.ContactMode && !root.groupTab)
            addSearch.forceInputFocus()
        else if (root.localLookupActive && root.lookupForGroups)
            groupSearch.forceInputFocus()
        else if (root.localLookupActive && bridge.mode === ChatBridge.ChatMode)
            chatSearch.forceInputFocus()
    }

    function openWorkspaceLookup() {
        closeFunctionMenu()
        if (bridge.mode === ChatBridge.ContactMode && !groupTab)
            bridge.openAddFriend()
        else
            localLookupActive = true
        Qt.callLater(restoreLookupFocus)
    }

    function closeLocalLookup() {
        if (lookupForGroups) {
            groupSearch.setText("") // 更新组件或剪贴板中的文本。
            bridge.groups.setFilter("")
            groupSearch.clearInputFocus()
        } else {
            clearConversationFilter()
            chatSearch.clearInputFocus()
        }
        localLookupActive = false
    }

    Shortcut {
        sequences: [StandardKey.Find]
        enabled: root.enabled && !root.modalOpen && root.lookupAvailable
            && (bridge.mode !== ChatBridge.ChatMode || root.visiblePane !== ChatBridge.ChatPage)
        onActivated: root.openWorkspaceLookup()
    }
    Shortcut {
        sequence: "Ctrl+K"
        enabled: root.enabled && !root.modalOpen && root.lookupAvailable
        onActivated: root.openWorkspaceLookup()
    }

    readonly property int listHeaderHeight: Theme.toolbarHeight

    readonly property int friendCount: bridge.friends.totalCount
    readonly property int visibleFriendCount: bridge.friends.count
    readonly property int pendingCount: bridge.applies.pendingCount
    readonly property int chatCount: bridge.conversations.activeCount
    readonly property bool hiddenChatsOnly: chatCount === 0 && bridge.conversations.count > 0
    // 有好友或有申请时，列表顶部保留「新的朋友」入口
    readonly property bool newFriendEntryVisible: bridge.mode === ChatBridge.ContactMode
        && !groupTab && (friendCount > 0 || pendingCount > 0)
    // 标签条只在联系人模式且有标签时出现；筛选只影响列表，不影响入口与空态判断
    readonly property bool tagBarVisible: bridge.mode === ChatBridge.ContactMode
        && contactTab === 0 && bridge.tagOptions.length > 0 && !compactIndex
    readonly property bool tagEmptyVisible: tagBarVisible && bridge.tagFilter.length > 0
        && visibleFriendCount === 0
    property bool tagFilterOpen: false // 标签「更多」浮层是否展开
    // 联系人页两个页签：0 好友 / 1 群聊。群聊只做本地筛选，不触发服务端搜索
    property int contactTab: 0
    readonly property bool groupTab: contactTab === 1
    readonly property int groupTotal: bridge.groups.totalCount

    // 任一模态浮层打开时，主内容不接收拖拽与快捷键
    readonly property bool modalOpen: dialogs.visible || createGroupDialog.visible
        || profileDialogs.visible || viewer.visible
        || bridge.conversationDeleteVisible || bridge.deleteConfirmVisible || bridge.logoutConfirmVisible
        || forwardDialog.visible
    onModalOpenChanged: {
        if (!modalOpen && (bridge.addFriendOpen || root.localLookupActive))
            Qt.callLater(root.restoreLookupFocus)
    }

    // 会话搜索无结果时，带关键词去联系人搜索
    function openContactSearchFor(keyword) {
        // 会话筛选没找到时，用原关键词打开联系人搜索。
        const q = String(keyword || "").trim()
        if (q.length === 0)
            return
        bridge.showContactMode()
        root.switchContactTab(0)
        bridge.openAddFriend()
        bridge.searchText = q
    }

    function clearConversationFilter() {
        chatSearch.setText("") // 更新组件或剪贴板中的文本。
        bridge.filteredConversations.filterText = ""
        conversationList.currentIndex = -1
    }

    function openFirstFilteredConversation() {
        if (bridge.filteredConversations.count <= 0)
            return
        conversationList.currentIndex = 0
        conversationList.positionViewAtIndex(0, ListView.Contain)
        Qt.callLater(function() {
            const item = conversationList.currentItem
            if (!item)
                return
            item.forceActiveFocus()
            item.activate(false)
        })
    }

    onTagBarVisibleChanged: if (!tagBarVisible) tagFilterOpen = false
    property bool functionMenuOpen: false

    // 窗口标题与"正在看"判定：最小化或切到别的应用时不能继续把当前会话算成已读
    readonly property int unreadTotal: bridge.unreadTotal
    readonly property var hostWindow: Window.window
    function refreshWindowTitle() {
        // 宿主窗口存在时用当前登录状态刷新它的标题。
        if (!hostWindow)
            return
        const count = bridge.unreadTotal
        hostWindow.title = count > 0 ? "(" + (count > 99 ? "99+" : count) + ") 云笺" : "云笺"
    }
    onUnreadTotalChanged: refreshWindowTitle()
    onHostWindowChanged: if (hostWindow) bridge.setWindowActive(hostWindow.active)
    Component.onCompleted: {
        refreshWindowTitle()
        if (hostWindow)
            bridge.setWindowActive(hostWindow.active)
        // 列表栏宽度取本机值，夹在允许范围内
        root.indexWidth = Math.max(root.minIndexWidth, Math.min(420, layoutPrefs.indexWidth || Theme.indexWidth))
    }
    Component.onDestruction: if (hostWindow) hostWindow.title = "云笺"
    Connections {
        target: root.hostWindow
        function onActiveChanged() {
            if (root.hostWindow)
                bridge.setWindowActive(root.hostWindow.active)
        }
    }

    // 右栏实际可显示的页面：区域与页面不匹配、或资料/会话数据已失效时统一落占位页，
    // 避免出现"左边已经切走、右边还停着旧页面"的割裂状态
    readonly property int visiblePane: {
        const pane = bridge.pane
        if (bridge.mode === ChatBridge.ChatMode) {
            if (pane === ChatBridge.ApplyFriendPage
                || pane === ChatBridge.UserInfoPage || pane === ChatBridge.GeneralPage)
                return ChatBridge.EmptyPane
            if (pane === ChatBridge.ChatPage && bridge.currentThreadId <= 0 && bridge.currentUid <= 0)
                return ChatBridge.EmptyPane
            if (pane === ChatBridge.GroupInfoPage && bridge.groupInfoThreadId <= 0)
                return ChatBridge.EmptyPane
        } else if (bridge.mode === ChatBridge.ContactMode) {
            if (pane === ChatBridge.ChatPage
                || pane === ChatBridge.UserInfoPage || pane === ChatBridge.GeneralPage)
                return ChatBridge.EmptyPane
            if (pane === ChatBridge.GroupInfoPage && bridge.groupInfoThreadId <= 0)
                return ChatBridge.EmptyPane
            if (pane === ChatBridge.FriendInfoPage
                && (!bridge.profile || !(bridge.profile.uid > 0)))
                return ChatBridge.EmptyPane
        } else if (bridge.mode === ChatBridge.SettingsMode) {
            if (pane !== ChatBridge.UserInfoPage && pane !== ChatBridge.GeneralPage)
                return ChatBridge.EmptyPane
        }
        return pane
    }

    // 右栏空态跟着区域走：会话区说"聊天"，联系人区说"联系人"，不能混用
    readonly property string emptyTitle: {
        if (bridge.mode === ChatBridge.SettingsMode)
            return "设置"
        if (bridge.mode === ChatBridge.ContactMode) {
            if (root.groupTab)
                return root.groupTotal === 0 ? "还没有群聊" : "选择一个群聊，查看资料"
            if (friendCount === 0)
                return pendingCount > 0 ? "有 " + pendingCount + " 条好友申请待处理"
                                        : "还没有联系人"
            return pendingCount > 0 ? "有 " + pendingCount + " 条好友申请待处理"
                                    : "选择一位联系人，查看资料"
        }
        if (root.hiddenChatsOnly)
            return "会话已隐藏"
        return chatCount === 0 ? "还没有会话" : "选择一个会话"
    }
    readonly property string emptyBody: {
        if (bridge.mode === ChatBridge.SettingsMode)
            return "账号、外观与本地数据都在这里。"
        if (bridge.mode === ChatBridge.ContactMode) {
            if (root.groupTab)
                return root.groupTotal === 0
                    ? "从联系人里选几个人，发起一个群聊。"
                    : "在左侧选择一个群，查看成员与设置。"
            if (friendCount === 0)
                return pendingCount > 0 ? "同意申请后，就能开始聊天。"
                                        : "搜索用户名或 ID，寄出第一封好友申请。"
            return pendingCount > 0 ? "先处理好友申请，再开始聊天。"
                                    : "备注、标签与个性签名都在资料页。"
        }
        if (root.hiddenChatsOnly)
            return "可以通过搜索会话或联系人重新打开。"
        if (chatCount === 0)
            return friendCount === 0 ? "先加一位联系人，再开始第一段对话。"
                                     : "在联系人里选一位，开始第一段对话。"
        return "点开会话，接着上次的写。"
    }
    readonly property string emptyAction: {
        if (bridge.mode === ChatBridge.SettingsMode)
            return ""
        if (bridge.mode === ChatBridge.ContactMode) {
            if (root.groupTab)
                return root.groupTotal === 0 ? "发起群聊" : ""
            if (pendingCount > 0)
                return "查看申请"
            return friendCount === 0 ? "添加好友" : ""
        }
        if (root.hiddenChatsOnly)
            return "搜索会话"
        if (chatCount > 0)
            return ""
        if (friendCount === 0)
            return pendingCount > 0 ? "查看申请" : "添加好友"
        return "查看联系人"
    }

    // 关闭加号菜单：菜单本身负责收起，根属性只同步状态（提示、图标、悬停）
    function closeFunctionMenu() {
        if (typeof functionMenu !== "undefined" && functionMenu.visible)
            functionMenu.close()
        functionMenuOpen = false
    }

    function handlePlus() {
        if (bridge.mode === ChatBridge.ChatMode) {
            if (functionMenu.visible) {
                functionMenu.close()
                return
            }
            // 与消息右键同一套骨架：6px 上下留白、36 行高、16 图标槽
            // 加号在展开时贴右缘、收起时居中，菜单左沿取按钮左沿，两种宽度下都对齐
            const plusX = root.compactIndex
                ? root.sidebarWidth + (root.indexPanelWidth - 32) / 2
                : root.sidebarWidth + root.indexPanelWidth - 32 - 18
            functionMenu.open(plusX, 58, [
                { text: "添加好友", icon: "user", action: () => root.openAddFriendFromChat() },
                { text: "发起群聊", icon: "contacts", action: () => root.openGroupCreator() }
            ])
            functionMenuOpen = true
            return
        }
        if (root.groupTab) {
            bridge.openCreateGroup()
            return
        }
        if (bridge.addFriendOpen) {
            bridge.closeAddFriend()
            return
        }
        bridge.openAddFriend()
        Qt.callLater(root.restoreLookupFocus)
    }

    function switchContactTab(index) {
        if (root.contactTab === index)
            return
        root.localLookupActive = false
        root.contactTab = index
        root.tagFilterOpen = false
        root.closeFunctionMenu()
        bridge.closeAddFriend()
        bridge.clearSearch()
        bridge.groups.setFilter("")
        if (typeof addSearch !== "undefined")
            addSearch.setText("") // 更新组件或剪贴板中的文本。
        if (typeof groupSearch !== "undefined")
            groupSearch.setText("") // 更新组件或剪贴板中的文本。
        if (bridge.mode === ChatBridge.ContactMode
                && ((index === 0 && bridge.pane === ChatBridge.GroupInfoPage)
                    || (index === 1 && (bridge.pane === ChatBridge.FriendInfoPage
                                       || bridge.pane === ChatBridge.ApplyFriendPage))))
            bridge.clearContactSelection()
    }

    function openAddFriendFromChat() {
        root.closeFunctionMenu()
        bridge.showContactMode()
        root.switchContactTab(0)
        bridge.openAddFriend()
        Qt.callLater(root.restoreLookupFocus)
    }

    // 发起群聊：先收起功能菜单，再交给桥上打开弹层。
    // 必须定义在根对象上：MouseArea 的 onClicked 处于自己的作用域，
    // 直接写 openGroupCreator() 会在运行时报 ReferenceError（父项里的函数不在作用域链上）
    function openGroupCreator() {
        root.closeFunctionMenu() // 把界面上的建群动作交给 bridge 保存表单状态。
        bridge.openCreateGroup()
    }

    function runEmptyAction() {
        // 右侧空态根据当前区域执行不同入口，例如添加联系人或发起群聊。
        if (bridge.mode === ChatBridge.ContactMode) {
            if (root.groupTab) {
                bridge.openCreateGroup()
                return
            }
            if (pendingCount > 0)
                bridge.openApplyList()
            else if (friendCount === 0)
                bridge.openAddFriend()
            return
        }
        if (root.hiddenChatsOnly) {
            root.openWorkspaceLookup()
            return
        }
        if (friendCount === 0) {
            if (pendingCount > 0) {
                bridge.openApplyList()
            } else {
                bridge.showContactMode()
                bridge.openAddFriend()
            }
            return
        }
        bridge.showContactMode()
    }

    ChatBridge {
        id: bridge
        objectName: "chatBridge"
    }

    // 输入框是命令式更新的：bridge 变化时同步文本，避免绑定被打断后清不掉
    Connections {
        target: bridge
        function onSearchTextChanged() {
            addSearch.setText(bridge.searchText) // 更新组件或剪贴板中的文本。
        }
        function onModeChanged() {
            root.localLookupActive = false
            root.closeFunctionMenu()
            root.clearConversationFilter()
            if (bridge.mode !== ChatBridge.ContactMode)
                bridge.groups.setFilter("")
        }
        function onPaneChanged() {
            if (bridge.mode !== ChatBridge.ContactMode)
                return
            if (bridge.pane === ChatBridge.GroupInfoPage)
                root.switchContactTab(1)
            else if (bridge.pane === ChatBridge.FriendInfoPage || bridge.pane === ChatBridge.ApplyFriendPage)
                root.switchContactTab(0)
        }
        function onAddFriendOpenChanged() {
            if (bridge.addFriendOpen)
                Qt.callLater(root.restoreLookupFocus)
            else
                addSearch.clearInputFocus()
        }
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.sheet
    }

    // 整窗接收文件：拖到任意位置都交给输入区的同一套处理，覆盖层只负责提示
    DropArea {
        id: windowDrop
        anchors.fill: parent
        z: 600
        enabled: root.visiblePane === ChatBridge.ChatPage && !root.modalOpen

        Rectangle {
            anchors.fill: parent
            visible: windowDrop.containsDrag
            color: Qt.rgba(Theme.primary.r, Theme.primary.g, Theme.primary.b, 0.06)
            border.width: 2
            border.color: Qt.rgba(Theme.primary.r, Theme.primary.g, Theme.primary.b, 0.35)

            Text {
                anchors.centerIn: parent
                text: "松开以添加附件"
                color: Theme.primary
                font.pixelSize: Theme.fontBody
                font.weight: Font.Medium
            }
        }

        onEntered: (drag) => { drag.accepted = drag.hasUrls }
        onDropped: (drop) => {
            // 把放入区域的文件交给当前控件，按它支持的类型处理。
            if (drop.hasUrls)
                chatPage.acceptFiles(drop.urls)
            drop.acceptProposedAction()
        }
    }

    Row {
        anchors.fill: parent
        enabled: !root.modalOpen

        // 一级导航：整块墨色书脊；顶部只放带标签的两个入口，品牌不在这里重复。
        WorkspaceNavigation {
            id: navigation
            controller: bridge
            nativeButtonsAtTop: root.nativeButtonsInSidebar
            width: root.sidebarWidth
            height: parent.height
        }

        // 第二栏：标题、搜索框与列表。设置模式下整栏让位给 SettingsPanel
        Rectangle {
            id: indexPanel
            visible: bridge.mode !== ChatBridge.SettingsMode
            width: root.indexPanelAnimatedWidth
            clip: true
            height: parent.height
            color: Theme.indexBg

            Item {
                id: listHeader
                width: parent.width
                height: root.listHeaderHeight

                // 只把标题、统计和加号之间的留白交给窗口拖动。
                function isDragSpace(point: point): bool {
                    if (!contains(point) || plusButton.contains(mapToItem(plusButton, point.x, point.y)))
                        return false
                    for (const label of [indexTitle, indexCount]) {
                        if (label.opacity > 0 && label.contains(mapToItem(label, point.x, point.y)))
                            return false
                    }
                    return true
                }

                // 标题与统计随模式切换；加号在聊天页打开功能菜单，在联系人页打开加好友浮层
                Text {
                    id: indexTitle
                    x: 20
                    y: 10
                    opacity: root.compactIndex ? 0 : 1
                    Behavior on opacity { NumberAnimation { duration: root.indexDragging ? 0 : 120 } }
                    text: bridge.mode === ChatBridge.ChatMode ? "聊天" : "联系人"
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fontDisplay
                    font.weight: Font.DemiBold
                }
                Text {
                    id: indexCount
                    x: 20
                    y: 39
                    opacity: root.compactIndex ? 0 : 1
                    Behavior on opacity { NumberAnimation { duration: root.indexDragging ? 0 : 120 } }
                    text: bridge.mode === ChatBridge.ChatMode
                        ? (chatSearch.text.trim().length > 0
                            ? bridge.filteredConversations.count : root.chatCount) + " 个会话"
                        : root.groupTab ? root.groupTotal + " 个群聊"
                                        : bridge.friends.count + " 位好友"
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSmall
                }

                Rectangle {
                    id: plusButton
                    // 展开时贴右缘，收起成头像条时居中。
                    x: root.compactIndex ? (parent.width - width) / 2 : parent.width - width - 18
                    anchors.verticalCenter: parent.verticalCenter
                    width: 32
                    height: 32
                    radius: Theme.controlRadius
                    color: searchEntry.containsMouse || activeFocus ? Theme.selected : Theme.panelBg
                    activeFocusOnTab: true
                    Accessible.role: Accessible.Button
                    Accessible.name: bridge.mode === ChatBridge.ChatMode ? "更多功能"
                        : root.groupTab ? "发起群聊" : "添加好友"
                    Accessible.onPressAction: root.handlePlus()
                    Keys.onSpacePressed: root.handlePlus()
                    Keys.onReturnPressed: root.handlePlus()
                    AppIcon {
                        anchors.centerIn: parent
                        name: "plus"
                        size: 17
                        color: Theme.primary
                    }
                    MouseArea {
                        id: searchEntry
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.handlePlus()
                    }

                    AppToolTip {
                        text: bridge.mode === ChatBridge.ChatMode ? "更多功能"
                            : root.groupTab ? "发起群聊" : "添加好友"
                        // 功能菜单就贴在加号下方，菜单开着时收起提示，避免盖住第一项
                        hovered: searchEntry.containsMouse && !root.functionMenuOpen
                    }
                }
            }

            // 联系人页签：好友 / 群聊。下划线式，和标签筛选保持同一种语言
            Item {
                id: contactTabs
                visible: bridge.mode === ChatBridge.ContactMode
                enabled: !root.compactIndex
                opacity: root.compactIndex ? 0 : 1
                Behavior on opacity { NumberAnimation { duration: root.indexDragging ? 0 : 120 } }
                x: 20
                y: listHeader.height + 2
                width: parent.width - 40
                height: 32

                Row {
                    width: parent.width
                    height: parent.height
                    spacing: 22

                    Item {
                        id: friendTabItem
                        readonly property bool chosen: root.contactTab === 0
                        width: friendTabLabel.implicitWidth
                        height: parent.height
                        Text {
                            id: friendTabLabel
                            anchors.centerIn: parent
                            text: "好友"
                            color: friendTabItem.chosen ? Theme.textPrimary : Theme.textSecondary
                            font.pixelSize: Theme.fontSmall
                            font.weight: friendTabItem.chosen ? Font.Medium : Font.Normal
                        }
                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            height: 2
                            color: friendTabItem.chosen ? Theme.primary : "transparent"
                        }
                        MouseArea {
                            anchors.fill: parent
                            anchors.topMargin: -4
                            anchors.bottomMargin: -4
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.switchContactTab(0)
                        }
                    }

                    Item {
                        id: groupTabItem
                        readonly property bool chosen: root.contactTab === 1
                        width: groupTabLabel.implicitWidth
                        height: parent.height
                        Text {
                            id: groupTabLabel
                            anchors.centerIn: parent
                            text: "群聊"
                            color: groupTabItem.chosen ? Theme.textPrimary : Theme.textSecondary
                            font.pixelSize: Theme.fontSmall
                            font.weight: groupTabItem.chosen ? Font.Medium : Font.Normal
                        }
                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            height: 2
                            color: groupTabItem.chosen ? Theme.primary : "transparent"
                        }
                        MouseArea {
                            anchors.fill: parent
                            anchors.topMargin: -4
                            anchors.bottomMargin: -4
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.switchContactTab(1)
                        }
                    }
                }
            }

            // 折叠态用两枚图标保留好友 / 群聊切换
            Item {
                id: compactContactTabs
                visible: root.compactIndex && bridge.mode === ChatBridge.ContactMode
                x: 0
                y: listHeader.height + 2
                width: root.indexPanelWidth
                height: 28

                Row {
                    anchors.centerIn: parent
                    spacing: 4

                    Rectangle {
                        width: 26
                        height: 30
                        radius: Theme.controlRadius
                        color: root.contactTab === 0 ? Theme.panelBg
                             : (friendTabCompactArea.containsMouse ? Theme.panelAlt : "transparent")
                        border.width: root.contactTab === 0 ? 1 : 0
                        border.color: Theme.line
                        AppIcon {
                            anchors.centerIn: parent
                            name: "user"
                            size: 15
                            color: root.contactTab === 0 ? Theme.primary : Theme.textSecondary
                        }
                        MouseArea {
                            id: friendTabCompactArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.switchContactTab(0)
                        }
                        AppToolTip {
                            text: "好友"
                            hovered: friendTabCompactArea.containsMouse
                        }
                    }

                    Rectangle {
                        width: 26
                        height: 30
                        radius: Theme.controlRadius
                        color: root.contactTab === 1 ? Theme.panelBg
                             : (groupTabCompactArea.containsMouse ? Theme.panelAlt : "transparent")
                        border.width: root.contactTab === 1 ? 1 : 0
                        border.color: Theme.line
                        AppIcon {
                            anchors.centerIn: parent
                            name: "group"
                            size: 15
                            color: root.contactTab === 1 ? Theme.primary : Theme.textSecondary
                        }
                        MouseArea {
                            id: groupTabCompactArea
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.switchContactTab(1)
                        }
                        AppToolTip {
                            text: "群聊"
                            hovered: groupTabCompactArea.containsMouse
                        }
                    }
                }
            }

            // 两种模式共用同一个输入位置：聊天页筛会话，联系人页按页签搜索
            Item {
                id: searchArea
                x: root.listSearchInset
                y: listHeader.height + (bridge.mode === ChatBridge.ContactMode ? 44 : 6)
                width: parent.width - 2 * x
                height: 36
                enabled: !root.compactIndex
                opacity: root.compactIndex ? 0 : 1
                Behavior on opacity { NumberAnimation { duration: root.indexDragging ? 0 : 120 } }

                SearchField {
                    id: chatSearch
                    parent: root.localLookupFloating && !root.lookupForGroups ? localLookup.inputSlot : searchArea
                    anchors.fill: parent
                    visible: bridge.mode === ChatBridge.ChatMode
                    placeholder: "搜索会话"
                    inputObjectName: "chatSearchInput"
                    onTextEdited: (value) => {
                        // 把用户手动编辑后的文字同步到页面的表单状态。
                        bridge.filteredConversations.filterText = value
                        conversationList.currentIndex = -1
                    }
                    onAccepted: root.openFirstFilteredConversation()
                    onEscapePressed: root.closeLocalLookup()
                    onClearRequested: root.clearConversationFilter()
                    onFocusGained: { root.localLookupActive = true; root.closeFunctionMenu() }
                }
                SearchField {
                    id: addSearch
                    parent: root.compactIndex && bridge.addFriendOpen ? addFriendPopover.inputSlot : searchArea
                    anchors.fill: parent
                    visible: bridge.mode === ChatBridge.ContactMode && !root.groupTab
                    placeholder: "搜索用户名或 ID"
                    inputObjectName: "searchInput"
                    onTextEdited: (value) => bridge.searchText = value
                    onAccepted: bridge.search()
                    onEscapePressed: bridge.closeAddFriend()
                    onClearRequested: bridge.clearSearch()
                    onFocusGained: bridge.openAddFriend()
                }
                SearchField {
                    id: groupSearch
                    parent: root.localLookupFloating && root.lookupForGroups ? localLookup.inputSlot : searchArea
                    anchors.fill: parent
                    visible: bridge.mode === ChatBridge.ContactMode && root.groupTab
                    placeholder: "搜索群聊"
                    inputObjectName: "groupSearchInput"
                    onTextEdited: (value) => bridge.groups.setFilter(value)
                    onAccepted: groupsList.openFirstMatch()
                    onFocusGained: root.localLookupActive = true
                    onEscapePressed: root.closeLocalLookup()
                    onClearRequested: {
                        groupSearch.setText("") // 更新组件或剪贴板中的文本。
                        bridge.groups.setFilter("")
                    }
                }
            }

            ToolIcon {
                id: compactLookupButton
                objectName: "compactLookupButton"
                visible: root.compactIndex && root.lookupAvailable
                x: (parent.width - width) / 2
                y: listHeader.height + (compactContactTabs.visible ? 34 : 0) + 4
                kind: "search"
                label: bridge.mode === ChatBridge.ChatMode ? "搜索会话"
                    : root.groupTab ? "搜索群聊" : "搜索好友"
                usable: true
                onClicked: root.openWorkspaceLookup()
            }

            // 联系人页的标签筛选：下划线式标签，像信纸边缘的索引签，不再用实心胶囊。
            Item {
                id: contactTagBar
                visible: root.tagBarVisible
                x: 20
                y: searchArea.y + searchArea.height + 10
                width: parent.width - 40
                height: visible ? 30 : 0

                // 用文字度量估每个标签的宽度，决定这一行能放几个，避免依赖滚动。
                FontMetrics {
                    id: tagFont
                    font.pixelSize: Theme.fontSmall
                }

                readonly property int gap: 18
                readonly property int moreWidth: 40
                function chipWidth(text) {
                    // 用实际文字和卡片边距估算标签所占宽度。
                    return Math.max(28, Math.ceil(tagFont.advanceWidth(text)))
                }
                function countVisibleTags() {
                    // 逐个预留标签的宽度，给最后的“更多”入口留位置。
                    const options = bridge.tagOptions
                    let used = chipWidth("全部") + gap
                    let count = 0
                    for (let i = 0; i < options.length; ++i) {
                        const width = chipWidth(options[i]) + gap
                        const reserve = (i < options.length - 1) ? moreWidth + gap : 0
                        if (used + width + reserve > contactTagBar.width)
                            break
                        used += width
                        ++count
                    }
                    return count
                }

                readonly property var shownTags: {
                    const list = bridge.tagOptions.slice(0, countVisibleTags())
                    const current = bridge.tagFilter
                    if (current.length > 0 && list.indexOf(current) < 0) {
                        if (list.length > 0)
                            list[list.length - 1] = current
                        else
                            list.push(current)
                    }
                    return list
                }
                readonly property bool overflow: shownTags.length < bridge.tagOptions.length

                Row {
                    id: tagRow
                    width: parent.width
                    height: parent.height
                    spacing: contactTagBar.gap

                    Item {
                        id: allChip
                        readonly property bool chosen: bridge.tagFilter.length === 0
                        width: allLabel.implicitWidth
                        height: 30
                        anchors.verticalCenter: parent.verticalCenter
                        Text {
                            id: allLabel
                            anchors.centerIn: parent
                            text: "全部"
                            color: allChip.chosen ? Theme.textPrimary : Theme.textSecondary
                            font.pixelSize: Theme.fontSmall
                            font.weight: allChip.chosen ? Font.Medium : Font.Normal
                        }
                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            height: 2
                            color: allChip.chosen ? Theme.primary : "transparent"
                        }
                        MouseArea {
                            anchors.fill: parent
                            anchors.topMargin: -6
                            anchors.bottomMargin: -6
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                root.tagFilterOpen = false // 清除这组输入或选择。
                                bridge.clearTagFilter()
                            }
                        }
                    }

                    Repeater {
                        model: contactTagBar.shownTags
                        delegate: Item {
                            id: tagChip
                            readonly property bool chosen: bridge.tagFilter === modelData
                            width: tagLabel.implicitWidth
                            height: 30
                            anchors.verticalCenter: parent.verticalCenter
                            Text {
                                id: tagLabel
                                anchors.centerIn: parent
                                text: modelData
                                textFormat: Text.PlainText
                                color: tagChip.chosen ? Theme.textPrimary : Theme.textSecondary
                                font.pixelSize: Theme.fontSmall
                                font.weight: tagChip.chosen ? Font.Medium : Font.Normal
                            }
                            Rectangle {
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                height: 2
                                color: tagChip.chosen ? Theme.primary : "transparent"
                            }
                            MouseArea {
                                anchors.fill: parent
                                anchors.topMargin: -6
                                anchors.bottomMargin: -6
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    // 选定标签后收起筛选面板，再把条件交给联系人列表。
                                    root.tagFilterOpen = false
                                    bridge.setTagFilter(modelData)
                                }
                            }
                        }
                    }
                }

                Item {
                    visible: contactTagBar.overflow
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    width: contactTagBar.moreWidth
                    height: 30
                    Text {
                        anchors.centerIn: parent
                        text: "更多"
                        color: root.tagFilterOpen ? Theme.textPrimary : Theme.textSecondary
                        font.pixelSize: Theme.fontSmall
                    }
                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: 2
                        color: root.tagFilterOpen ? Theme.primary : "transparent"
                    }
                    MouseArea {
                        anchors.fill: parent
                        anchors.topMargin: -6
                        anchors.bottomMargin: -6
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.tagFilterOpen = !root.tagFilterOpen
                    }
                }
            }

            // 标签浮层的空白遮罩：点列表区域即可收起，不影响浮层本身
            MouseArea {
                visible: root.tagFilterOpen
                anchors.top: contactTagBar.bottom
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                z: 20
                onClicked: root.tagFilterOpen = false
            }

            TagFilterPopover {
                id: tagFilterPopover
                visible: root.tagFilterOpen
                x: contactTagBar.x
                y: contactTagBar.y + contactTagBar.height + 4
                width: contactTagBar.width
                z: 26
                controller: bridge
                onTagChosen: (tag) => {
                    root.tagFilterOpen = false // 将所选标签交给联系人模型，再收起筛选浮层。
                    bridge.setTagFilter(tag)
                }
                onDismissed: root.tagFilterOpen = false
                onVisibleChanged: if (visible) forceActiveFocus()
            }

            // 筛选后没有匹配的好友：给一句提示，但不影响「新的朋友」入口与空态引导
            Text {
                visible: root.tagEmptyVisible
                anchors.top: contactTagBar.bottom
                anchors.topMargin: 40
                anchors.horizontalCenter: parent.horizontalCenter
                text: "「" + bridge.tagFilter + "」下还没有好友"
                textFormat: Text.PlainText
                color: Theme.textHint
                font.pixelSize: Theme.fontSmall
            }

            // 折叠态没有整行的「新的朋友」，用一个头像位保留申请入口
            Item {
                id: compactNewFriend
                visible: root.compactIndex && root.newFriendEntryVisible
                activeFocusOnTab: true
                Accessible.role: Accessible.Button
                Accessible.name: root.pendingCount > 0
                    ? "新的朋友，" + root.pendingCount + " 条申请待处理" : "新的朋友"
                Accessible.onPressAction: bridge.openApplyList()
                Keys.onSpacePressed: bridge.openApplyList()
                Keys.onReturnPressed: bridge.openApplyList()
                x: 0
                y: listHeader.height + 6 + (compactContactTabs.visible ? 34 : 0) + 38
                width: root.indexPanelWidth
                height: 56

                Rectangle {
                    anchors.centerIn: parent
                    width: Theme.compactIndexTileSize
                    height: width
                    radius: 12
                    color: compactFriendArea.containsMouse || compactNewFriend.activeFocus
                        || root.visiblePane === ChatBridge.ApplyFriendPage ? Theme.selected : Theme.panelAlt

                    AppIcon {
                        anchors.centerIn: parent
                        name: "contacts"
                        size: 20
                        color: Theme.primary
                    }

                    Rectangle {
                        visible: root.pendingCount > 0
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.rightMargin: -4
                        anchors.topMargin: -4
                        width: 18
                        height: 18
                        radius: 9
                        color: Theme.seal
                        Text {
                            anchors.centerIn: parent
                            text: root.pendingCount > 9 ? "9+" : root.pendingCount
                            color: Theme.onSeal
                            font.pixelSize: Theme.fontCaption
                        }
                    }

                    MouseArea {
                        id: compactFriendArea
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: bridge.openApplyList()
                    }
                }

                AppToolTip {
                    text: "新的朋友"
                    hovered: compactFriendArea.containsMouse
                }
            }

            // 会话列表：单聊与群聊合成一张表，按最后消息时间倒序；
            // 联系人列表仍用好友模型，两边不再共用同一个 delegate
            ConversationList {
                id: conversationList
                readonly property bool inLookup: root.localLookupFloating && bridge.mode === ChatBridge.ChatMode
                parent: inLookup ? localLookup.resultsSlot : indexPanel
                controller: bridge
                compactIndex: root.compactIndex && !inLookup
                indexAnimating: root.indexAnimating
                indexDragging: root.indexDragging
                visiblePane: root.visiblePane
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: inLookup ? parent.top : (root.compactIndex ? listHeader.bottom : searchArea.bottom)
                anchors.topMargin: inLookup ? 0 : (root.compactIndex ? 44 : 17)
                anchors.bottom: parent.bottom
                visible: bridge.mode === ChatBridge.ChatMode
                    && !(chatSearch.text.trim().length > 0
                         && bridge.filteredConversations.count === 0)
                onClearFilterRequested: {
                    root.localLookupActive = false // 清掉此处的列表筛选，而不是重建聊天会话。
                    if (chatSearch.text.length > 0)
                        root.clearConversationFilter()
                    Qt.callLater(conversationList.revealCurrentConversation)
                }
                onComposerFocusRequested: { root.localLookupActive = false; chatPage.focusComposer() }
                onMenuRequested: (x, y, items) => {
                    // 把行内菜单坐标转换到工作区坐标再打开弹层。
                    const point = conversationList.mapToItem(root, x, y)
                    friendMenu.open(point.x, point.y, items)
                }
            }

            // 会话筛选没有结果：给一条去联系人搜索的明确出口
            Rectangle {
                id: noResultBox
                readonly property bool inLookup: conversationList.inLookup
                readonly property string query: chatSearch.text.trim()
                parent: inLookup ? localLookup.resultsSlot : indexPanel
                visible: bridge.mode === ChatBridge.ChatMode
                    && bridge.filteredConversations.count === 0
                    && (inLookup || (!root.compactIndex && query.length > 0))
                x: 20
                y: inLookup ? 12 : searchArea.y + searchArea.height + 28
                width: parent.width - 40
                height: 58
                color: "transparent"
                z: 10

                Column {
                    width: parent.width
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 10
                    Text {
                        width: parent.width
                        text: noResultBox.query.length > 0 ? "没有找到会话" : "还没有会话"
                        horizontalAlignment: Text.AlignHCenter
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fontSmall
                    }
                    AppLink {
                        visible: noResultBox.query.length > 0
                        width: parent.width
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                        color: noResultArea.containsMouse || activeFocus ? Theme.primary : Theme.textSecondary
                        font.underline: noResultArea.containsMouse || activeFocus
                        text: "在联系人里找「" + noResultBox.query + "」"
                        onClicked: root.openContactSearchFor(noResultBox.query)
                    }
                }

                MouseArea {
                    id: noResultArea
                    anchors.fill: parent
                    enabled: noResultBox.query.length > 0
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.openContactSearchFor(noResultBox.query)
                }
            }

            // 联系人列表：只显示好友，按加好友顺序；标签筛选只作用于这张表
            ContactFriendList {
                id: friendsList
                controller: bridge
                compactIndex: root.compactIndex
                indexAnimating: root.indexAnimating
                indexDragging: root.indexDragging
                visiblePane: root.visiblePane
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: root.compactIndex ? listHeader.bottom
                           : (root.tagBarVisible ? contactTagBar.bottom : searchArea.bottom)
                anchors.topMargin: root.compactIndex
                    ? (compactNewFriend.visible ? 62 : 6) + (compactContactTabs.visible ? 34 : 0) + 38
                    : (root.tagBarVisible ? 8 : 8)
                anchors.bottom: parent.bottom
                visible: bridge.mode === ChatBridge.ContactMode && !root.groupTab
                newFriendEntryVisible: root.newFriendEntryVisible && !root.compactIndex
                onSearchFocusRequested: root.openWorkspaceLookup()
            }

            // 群聊列表：按「我管理的群 / 我加入的群」分两段，段标题可收起；
            // 行本身仍与好友行同一套行高、头像、选中态
            ContactGroupList {
                id: groupsList
                readonly property bool inLookup: root.localLookupFloating && root.lookupForGroups
                parent: inLookup ? localLookup.resultsSlot : indexPanel
                controller: bridge
                compactIndex: root.compactIndex && !inLookup
                indexAnimating: root.indexAnimating
                indexDragging: root.indexDragging
                visiblePane: root.visiblePane
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: inLookup ? parent.top : (root.compactIndex ? listHeader.bottom : searchArea.bottom)
                anchors.topMargin: inLookup ? 0 : (root.compactIndex ? 44 + (compactContactTabs.visible ? 34 : 0) : 10)
                anchors.bottom: parent.bottom
                visible: bridge.mode === ChatBridge.ContactMode && root.groupTab
                    && root.groupTotal > 0
                onGroupChosen: if (inLookup) root.closeLocalLookup()
            }

            Text {
                parent: groupsList.inLookup ? localLookup.resultsSlot : indexPanel
                visible: bridge.mode === ChatBridge.ContactMode && root.groupTab
                    && bridge.groups.count === 0 && (groupsList.inLookup || root.groupTotal > 0)
                anchors.horizontalCenter: parent.horizontalCenter
                y: groupsList.inLookup ? 24 : searchArea.y + searchArea.height + 44
                text: root.groupTotal > 0 ? "没有找到这个群" : "还没有群聊"
                color: Theme.textSecondary
                font.pixelSize: Theme.fontSmall
            }

            Rectangle {
                anchors.right: parent.right
                width: 1
                height: parent.height
                color: Theme.line
            }
        }

        // 设置栏与列表栏同宽，切换模式时左侧不跳动
        SettingsPanel {
            width: root.indexPanelAnimatedWidth
            compact: root.compactIndex
            height: parent.height
            visible: bridge.mode === ChatBridge.SettingsMode
            controller: bridge
            onAboutRequested: aboutDialog.open()
        }

        // 右侧内容区：按 pane 切换页面，实例常驻以保留输入草稿和滚动位置
        Item {
            id: contentPane
            width: parent.width - root.sidebarWidth - root.indexPanelAnimatedWidth
            height: parent.height

            // 分隔条跨在第二栏右边缘上：拖动改宽度，双击恢复 280
            Item {
                id: splitter
                x: -5
                width: 10
                height: parent.height
                z: 100
                // 头像条状态下也保留这条把手：可以像展开态一样直接拖出宽度
                visible: true

                Rectangle {
                    anchors.fill: parent
                    // 只在真正拖动时亮蓝条：hover 时靠光标和把手提示，松手立刻消失
                    color: splitterArea.pressed
                        ? Qt.rgba(Theme.primary.r, Theme.primary.g, Theme.primary.b, 0.18)
                        : "transparent"
                }

                MouseArea {
                    id: splitterArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.SizeHorCursor
                    onPressed: (mouse) => root.beginIndexDrag(mapToItem(null, mouse.x, mouse.y).x)
                    onPositionChanged: (mouse) => {
                        // 用当前指针位置更新拖动中的布局或滚动状态。
                        if (pressed)
                            root.updateIndexDrag(mapToItem(null, mouse.x, mouse.y).x)
                    }
                    onReleased: root.endIndexDrag()
                    onDoubleClicked: {
                        root.indexDragging = false
                        if (root.compactIndex) {
                            root.indexAnimating = true
                            indexAnimTimer.restart()
                            root.compactMode = 0
                            return
                        }
                        root.indexAnimating = true
                        indexAnimTimer.restart()
                        root.indexWidth = Theme.indexWidth
                        root.layoutPrefs.indexWidth = Theme.indexWidth
                    }
                }
            }

            // 整条分隔条附近 28px 都能唤起把手：鼠标一靠近列表边界就浮出，不用瞄准中线
            Item {
                x: -14
                width: 28
                height: parent.height
                z: 115
                HoverHandler {
                    id: boundaryHover
                    cursorShape: Qt.SplitHCursor
                }
            }

            // 收起把手：鼠标靠近分隔条时，在中点浮出一枚小按钮，点击切窄窗。
            // 展开后同一位置反向，窄窗状态下也一直可达。
            Item {
                id: indexHandle
                visible: !root.indexDragging || handleArea.pressed
                x: -12
                width: 24
                height: 56
                anchors.verticalCenter: parent.verticalCenter
                z: 120

                Rectangle {
                    anchors.centerIn: parent
                    width: 20
                    height: 48
                    radius: 9
                    color: handleArea.containsMouse ? Theme.panelBg : Theme.sheet
                    border.width: 1
                    border.color: handleArea.containsMouse ? Theme.line : Theme.lineSoft
                    opacity: !root.indexDragging
                        && (boundaryHover.hovered || handleArea.containsMouse) ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: 120 } }

                    AppIcon {
                        anchors.centerIn: parent
                        name: root.compactIndex ? "chevronRight" : "chevronLeft"
                        size: 13
                        color: Theme.textSecondary
                    }
                }

                MouseArea {
                    id: handleArea
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onPressed: (mouse) => root.beginIndexDrag(mapToItem(null, mouse.x, mouse.y).x)
                    onPositionChanged: (mouse) => {
                        // 用当前指针位置更新拖动中的布局或滚动状态。
                        if (pressed)
                            root.updateIndexDrag(mapToItem(null, mouse.x, mouse.y).x)
                    }
                    onReleased: root.endIndexDrag()
                    // 拖过之后不再触发“点击切换”，避免松手又弹回原状态
                    onClicked: if (!root.indexDragMoved) root.toggleIndex()
                }

                AppToolTip {
                    text: bridge.mode === ChatBridge.SettingsMode
                        ? (root.compactIndex ? "展开设置" : "收起设置")
                        : (root.compactIndex ? "展开列表" : "收起为头像条")
                    hovered: handleArea.containsMouse
                }
            }

            Column {
                anchors.centerIn: parent
                width: Math.min(360, parent.width - 80)
                spacing: 18
                visible: root.visiblePane === ChatBridge.EmptyPane
                    && !addFriendPopover.visible && !localLookup.visible
                opacity: visible ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                PaperCompanion {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 160
                    height: 112
                    compact: true
                }
                Text {
                    width: parent.width
                    text: root.emptyTitle
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fontTitle
                    font.weight: Font.Medium
                }
                Text {
                    width: parent.width
                    text: root.emptyBody
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSmall
                    lineHeight: 1.45
                }
                AppButton {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 150
                    height: 38
                    visible: root.emptyAction.length > 0
                    text: root.emptyAction
                    onClicked: root.runEmptyAction()
                }
            }

            // 四个页面共用这块区域，只切 visible；聊天页负责提交，清空由外层在成功后调用
            ChatPage {
                id: chatPage
                objectName: "currentChatPage"
                anchors.fill: parent
                visible: root.visiblePane === ChatBridge.ChatPage
                bridge: bridge
                currentUid: bridge.currentUid
                currentThreadId: bridge.currentThreadId
                currentKind: bridge.currentKind
                groupInfo: bridge.groupInfo
                mentionCandidates: bridge.mentionCandidates
                title: bridge.currentName
                subtitle: bridge.currentSubtitle
                messages: bridge.messages
                blockedText: bridge.chatBlockedText
                peerClosed: bridge.chatPeerClosed
                canRequestFriend: bridge.chatCanRequestFriend
                onProfileRequested: bridge.openProfileFromChat(bridge.currentUid)
                onGroupInfoRequested: bridge.openGroupInfo()
                onMediaViewRequested: (items, index) => viewer.openPlaylist(items, index)
                onSendRequested: (parts) => {
                    // 把输入内容交给桥接发送，随后按实际接受的条数收尾。
                    const sentCount = bridge.sendParts(parts)
                    if (sentCount <= 0)
                        return
                    if (sentCount === parts.length)
                        chatPage.clearInput()
                    else
                        chatPage.keepUnsent(parts, sentCount)
                    chatPage.sent()
                }
            }
            FriendInfoPage {
                anchors.fill: parent
                visible: root.visiblePane === ChatBridge.FriendInfoPage
                opacity: visible ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                profile: bridge.profile
                controller: bridge
                onChatRequested: {
                    bridge.openChat(bridge.profile.uid)
                    Qt.callLater(conversationList.revealCurrentConversation)
                }
                onDeleteRequested: bridge.askDeleteFriend(bridge.profile.uid)
                onBackRequested: bridge.backFromProfile()
                onEditRelationRequested: profileDialogs.openRemark(bridge.profile.uid,
                                                                  bridge.profile.displayName,
                                                                  bridge.profile.name,
                                                                  bridge.profile.icon,
                                                                  bridge.profile.remark,
                                                                  bridge.profile.tags || [])
            }
            GroupInfoPage {
                anchors.fill: parent
                visible: root.visiblePane === ChatBridge.GroupInfoPage
                opacity: visible ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                controller: bridge
                onBackRequested: bridge.mode === ChatBridge.ContactMode
                    ? bridge.backToContactList() : bridge.backToChat()
                onChatRequested: {
                    bridge.openGroupFromInfo()
                    Qt.callLater(conversationList.revealCurrentConversation)
                }
            }
            ApplyFriendPage {
                anchors.fill: parent
                visible: root.visiblePane === ChatBridge.ApplyFriendPage
                opacity: visible ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                applies: bridge.applies
                onAuthRequested: (uid, name, desc) => dialogs.openAuthDialog(uid, name, desc)
                onChatRequested: (uid) => bridge.openChat(uid)
            }
            UserInfoPage {
                id: userInfoPage
                anchors.fill: parent
                visible: root.visiblePane === ChatBridge.UserInfoPage
                opacity: visible ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                controller: bridge
                onEditAvatarRequested: avatarEditor.chooseImage()
                onEditProfileRequested: (field) => profileDialogs.openSelf(field)
            }
            GeneralSettingsPage {
                anchors.fill: parent
                visible: root.visiblePane === ChatBridge.GeneralPage
                opacity: visible ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
                controller: bridge
            }
        }
    }

    WorkspaceLookup {
        id: localLookup
        objectName: "workspaceLookup"
        visible: root.localLookupFloating && root.lookupAvailable && !root.modalOpen
        x: root.lookupLeft
        y: Math.min(64, root.height / 5)
        width: root.lookupWidth
        readonly property int matchCount: root.lookupForGroups
            ? bridge.groups.count : bridge.filteredConversations.count
        readonly property real resultsHeight: matchCount * (Theme.listRowHeight + 2)
            + (root.lookupForGroups ? 34 * Math.min(2, matchCount) : 0)
        height: Math.min(352, root.height - y - 18,
            matchCount > 0 ? body.y + resultsSlot.y + resultsHeight + 8 + border.width : 152)
        title: root.lookupForGroups ? "搜索群聊" : "搜索会话"
        z: 18
        onCloseRequested: root.closeLocalLookup()
        onVisibleChanged: if (visible && !root.indexDragging) reveal.restart()
        NumberAnimation {
            id: reveal
            target: localLookup
            property: "opacity"
            from: 0
            to: 1
            duration: 130
        }
    }

    AddFriendPopover {
        id: addFriendPopover
        objectName: "addFriendPopover"
        visible: bridge.mode === ChatBridge.ContactMode && bridge.addFriendOpen
            && !root.groupTab && !root.modalOpen
        x: root.compactIndex ? root.lookupLeft : root.sidebarWidth + searchArea.x
        y: root.compactIndex ? Math.min(64, root.height / 5) : searchArea.y + searchArea.height + 5
        width: root.compactIndex ? root.lookupWidth : Math.min(Math.max(244, searchArea.width), root.width - x - 14)
        maxHeight: Math.max(1, root.height - y - 14)
        z: 18
        floatingInput: root.compactIndex
        controller: bridge
        onApplyRequested: (uid, name) => dialogs.openApplyDialog(uid, name)
        onRetryRequested: Qt.callLater(root.restoreLookupFocus)
        Behavior on x {
            enabled: !root.indexDragging && addFriendPopover.visible
            NumberAnimation { duration: 160; easing.type: Easing.OutCubic }
        }
        Behavior on y {
            enabled: !root.indexDragging && addFriendPopover.visible
            NumberAnimation { duration: 160; easing.type: Easing.OutCubic }
        }
        Behavior on width {
            enabled: !root.indexDragging && addFriendPopover.visible
            NumberAnimation { duration: 160; easing.type: Easing.OutCubic }
        }
    }

    // 聊天页加号的功能菜单：与右键菜单同一个组件，位置挂在加号下方
    ContextMenu {
        id: functionMenu
        anchors.fill: parent
        onClosed: root.functionMenuOpen = false
    }

    // 发起群聊：Popup 自己处理模态与焦点，打开时底层 Row 由 dialogs 之外单独禁用
    AboutDialog {
        id: aboutDialog
    }

    CreateGroupDialog {
        id: createGroupDialog
        controller: bridge
        visible: bridge.createGroupOpen
    }

    ForwardDialog {
        id: forwardDialog
        controller: bridge
        open: chatPage.visible && chatPage.forwardOpen
        count: chatPage.selectedCount
        mergeMode: chatPage.mergeMode
        onTargetChosen: (threadId, kind, uid) => chatPage.chooseForwardTarget(threadId, kind, uid)
        onCloseRequested: {
            chatPage.forwardOpen = false // 关闭时清理本弹层持有的状态，并回到原交互位置。
            if (!chatPage.selecting)
                chatPage.selectedItems = []
        }
    }

    // 好友表单是覆盖层，打开时禁用底层 Row；头像编辑器独立于页面，避免切页被销毁
    FriendDialogs {
        id: dialogs
        anchors.fill: parent
        controller: bridge
    }

    // 资料编辑与备注编辑共用一套弹层，和好友表单一样覆盖整个聊天区
    ProfileDialogs {
        id: profileDialogs
        anchors.fill: parent
        controller: bridge
        onAvatarEditRequested: avatarEditor.chooseImage()
    }

    AvatarEditor {
        id: avatarEditor
        onAvatarSaved: userInfoPage.avatarSaved = true
    }

    // 图片/视频查看器覆盖整个聊天区，打开时压在页面与弹层之上
    ViewerOverlay {
        id: viewer
        anchors.fill: parent
    }

    // 会话整理菜单：置顶、免打扰、标记未读、隐藏和删除会话。
    // 发消息由点击会话完成，删除好友只在资料页出现
    ContextMenu {
        id: friendMenu
        anchors.fill: parent
    }

    Connections {
        target: bridge
        function onGroupChanged() {
            // 群设置可能在菜单已打开时才回包，就地更新免打扰项。
            if (friendMenu.visible)
                friendMenu.items = friendMenu.items.map(
                    item => item.refreshMuteAction ? item.refreshMuteAction() : item)
        }
        function onMuteChangeFailed(message) {
            muteNoticeText.text = message
            muteNoticeTimer.restart()
        }
    }

    Rectangle {
        visible: muteNoticeText.text.length > 0
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 14
        width: Math.min(parent.width - 48, muteNoticeText.implicitWidth + 28)
        height: Math.max(30, muteNoticeText.implicitHeight + 12)
        radius: Theme.controlRadius
        color: Theme.panelAlt
        border.width: 1
        border.color: Theme.line
        z: friendMenu.z + 1

        Text {
            id: muteNoticeText
            anchors.fill: parent
            anchors.leftMargin: 14
            anchors.rightMargin: 14
            color: Theme.textSecondary
            font.pixelSize: Theme.fontCaption
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
        }

        Timer {
            id: muteNoticeTimer
            interval: 2600
            onTriggered: muteNoticeText.text = ""
        }
    }

    // 删除会话需要确认。打开搜索命中的会话时会恢复其列表入口。
    ConfirmDialog {
        id: deleteConversationConfirm
        title: "删除会话"
        body: "删除「" + bridge.conversationDeleteTitle + "」的会话？"
            + "这台设备上的聊天记录会被清除。收到新消息时，会话会重新出现。"
        confirmText: "删除会话"
        danger: true
        onConfirmed: bridge.confirmDeleteConversation()
        onCancelled: bridge.cancelDeleteConversation()
    }

    ConfirmDialog {
        id: deleteConfirm
        title: "删除好友"
        body: "删除「" + bridge.deleteTargetName + "」？对方不会收到通知，"
            + "你们的历史消息仍会保留，但不能再发消息。"
        confirmText: "删除好友"
        danger: true
        onConfirmed: {
            // 确认后才把选定的目标交给业务入口，关闭弹层本身不会提交。
            bridge.confirmDeleteFriend()
            close()
        }
        onCancelled: bridge.cancelDeleteFriend()
    }

    ConfirmDialog {
        id: logoutConfirm
        title: "退出登录"
        body: "退出后会断开与服务器的连接。这台设备上的聊天记录与草稿会保留，"
            + "正在编辑但还没发送的附件不会保留。"
        confirmText: "退出登录"
        danger: false
        onConfirmed: {
            // 确认后才把选定的目标交给业务入口，关闭弹层本身不会提交。
            bridge.confirmLogout()
            close()
        }
        onCancelled: bridge.cancelLogout()
    }

    Connections {
        target: bridge
        function onConversationDeleteChanged() {
            if (bridge.conversationDeleteVisible)
                deleteConversationConfirm.ask()
            else
                deleteConversationConfirm.close()
        }
        function onDeleteConfirmChanged() {
            if (bridge.deleteConfirmVisible)
                deleteConfirm.ask()
            else
                deleteConfirm.close()
        }
        function onLogoutConfirmChanged() {
            if (bridge.logoutConfirmVisible)
                logoutConfirm.ask()
            else
                logoutConfirm.close()
        }
    }

}
