import QtQuick
import QtQuick.Controls
import YunJian

// 点击当前会话行可以回到空态，键盘浏览与菜单复用同一份会话索引。

ListView {
    id: conversationList

    required property ChatBridge controller
    property bool compactIndex: false
    property bool indexAnimating: false
    property bool indexDragging: false
    property int visiblePane: ChatBridge.EmptyPane

    signal clearFilterRequested()
    signal composerFocusRequested()
    signal menuRequested(real x, real y, var items)

    function muteMenuItem(threadId, available) {
        const muted = controller.threadMuted(threadId)
        const pending = controller.threadMutePending(threadId)
        return {
            text: pending ? "正在保存…" : (muted ? "取消免打扰" : "消息免打扰"),
            icon: muted ? "bellOff" : "bell",
            enabled: available && !pending,
            action: () => conversationList.controller.toggleThreadMute(threadId),
            refreshMuteAction: () => conversationList.muteMenuItem(threadId, available)
        }
    }

    function revealCurrentConversation() {
        // 搜索与隐藏都会改变代理行号，用源模型索引找到实际显示的位置。
        if (!visible || controller.currentThreadId <= 0)
            return
        const source = controller.conversations
        const row = source.indexOfThread(controller.currentThreadId)
        if (row < 0)
            return
        const target = controller.filteredConversations.mapFromSource(source.index(row, 0))
        if (target.valid) {
            currentIndex = target.row
            positionViewAtIndex(target.row, ListView.Contain)
        }
    }

    // 会话列表用方向键移动、打开会话并保留键盘焦点。
    function step(delta) {
        const count = conversationList.controller.filteredConversations.count
        if (count <= 0)
            return
        const base = conversationList.currentIndex < 0 ? (delta > 0 ? -1 : 0)
                                                       : conversationList.currentIndex
        const next = Math.max(0, Math.min(count - 1, base + delta))
        conversationList.currentIndex = next
        conversationList.positionViewAtIndex(next, ListView.Contain)
        Qt.callLater(function() {
            const item = conversationList.currentItem
            if (!item)
                return
            item.forceActiveFocus()
            item.activate(false)
        })
    }

    clip: true
    model: conversationList.controller.filteredConversations
    spacing: 2
    boundsBehavior: Flickable.StopAtBounds
    activeFocusOnTab: true
    Keys.onDownPressed: (event) => {
        conversationList.step(1);
        event.accepted = true
    }
    Keys.onUpPressed: (event) => {
        conversationList.step(-1);
        event.accepted = true
    }
    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

    delegate: Item {
        id: convRow
        width: conversationList.width
        height: conversationList.compactIndex ? 56 : Theme.listRowHeight
        readonly property bool chosen: (conversationList.visiblePane === ChatBridge.ChatPage
            || conversationList.visiblePane === ChatBridge.GroupInfoPage
            || (conversationList.controller.mode === ChatBridge.ChatMode
                && conversationList.visiblePane === ChatBridge.FriendInfoPage))
            && (group ? model.threadId > 0 && conversationList.controller.currentThreadId === model.threadId
                      : model.uid > 0 && conversationList.controller.currentUid === model.uid)
        readonly property bool group: model.kind === 2
        // 时间与「…」共用行尾同一个槽位：悬停时时间淡出，按钮淡入，互不挤压
        readonly property bool rowHovered: convArea.containsMouse
        activeFocusOnTab: true
        Accessible.role: Accessible.Button
        Accessible.name: model.displayName
        Accessible.onPressAction: activate(true)
        Keys.onSpacePressed: activate(true)
        Keys.onReturnPressed: activate(true)
        Keys.onEnterPressed: activate(true)
        Keys.onDownPressed: (event) => {
            conversationList.step(1);
            event.accepted = true
        }
        Keys.onUpPressed: (event) => {
            conversationList.step(-1);
            event.accepted = true
        }
        // Esc 结束当前输入或选中状态，交给调用方恢复焦点。
        Keys.onEscapePressed: (event) => {
            conversationList.composerFocusRequested();
            event.accepted = true
        }
        onActiveFocusChanged: {
            // 键盘焦点进入时同步当前选中控件与列表位置。
            if (activeFocus)
                conversationList.positionViewAtIndex(index, ListView.Contain)
        }
        // 程序化打开会话（通知、快捷键）时也同步游标，键盘导航从当前会话继续
        onChosenChanged: if (chosen) conversationList.currentIndex = index

        function activate(toggleSelection) {
            conversationList.currentIndex = index
            if (chosen && toggleSelection) {
                conversationList.controller.clearConversation()
                conversationList.currentIndex = -1
                conversationList.clearFilterRequested()
                return
            }
            if (chosen && conversationList.visiblePane === ChatBridge.ChatPage) {
                conversationList.composerFocusRequested()
                return
            }
            if (group)
                conversationList.controller.openGroup(model.threadId)
            else
                conversationList.controller.openChat(model.uid)
            conversationList.clearFilterRequested()
        }

        // 会话菜单只做"整理"，不再重复点击行就能完成的"发消息"。
        // 删除好友属于关系操作，只留在好友资料页，避免在列表里误触
        function openMenu(px, py) {
            // 先把当前行的事实抓成常量：菜单开着时列表可能因新消息重排，
            // 闭包不能再依赖已经失效的 delegate model
            const threadId = model.threadId
            const title = model.displayName
            const pinned = model.pinned
            const items = [
                { text: pinned ? "取消置顶" : "置顶会话", icon: "pin",
                  action: () => conversationList.controller.setThreadPinned(threadId, !pinned) },
                conversationList.muteMenuItem(threadId, model.leftState === 0)
            ]
            items.push({ text: "标记为未读", icon: "mail",
                         action: () => conversationList.controller.markThreadUnread(threadId) })
            if (!model.hidden) {
                items.push({ text: "不显示聊天", icon: "eyeOff",
                             action: () => conversationList.controller.hideThread(threadId) })
            }
            items.push({ text: "删除会话", icon: "trash",
                         action: () => conversationList.controller.askDeleteConversation(threadId, title) })
            conversationList.menuRequested(px, py, items)
        }

        // 右键仍保留为快捷方式，但内容与会话菜单一致
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.RightButton
            onClicked: (mouse) => {
                // 点击后打开对应的页面或浮层。
                const point = mapToItem(conversationList, mouse.x, mouse.y)
                convRow.openMenu(point.x, point.y)
            }
        }

        Rectangle {
            x: 8
            y: conversationList.compactIndex ? 4 : 2
            width: conversationList.compactIndex ? convRow.width - 16 : parent.width - 16
            height: conversationList.compactIndex ? 48 : parent.height - 4
            radius: Theme.panelRadius
            color: convRow.chosen ? Theme.panelBg : "transparent"
            border.width: convRow.chosen ? 1 : 0
            border.color: Theme.line

            // 悬停用一层纸色叠在卡上：透明直接插值到纸色会先闪一层灰
            Rectangle {
                anchors.fill: parent
                radius: parent.radius
                color: Theme.selected
                opacity: !convRow.chosen && (convArea.containsMouse || convRow.activeFocus) ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120 } }
            }

            Rectangle {
                visible: convRow.chosen && !conversationList.compactIndex
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.topMargin: 8
                anchors.bottomMargin: 8
                width: 2
                radius: 1
                color: Theme.primary
            }
        }
        Avatar {
            id: convAvatar
            x: conversationList.compactIndex ? (parent.width - width) / 2 : 20
            width: 40
            height: 40
            radius: 10
            anchors.verticalCenter: parent.verticalCenter
            source: model.icon
            name: model.displayName
            group: convRow.group
            Behavior on x {
                NumberAnimation { duration: conversationList.indexDragging ? 0 : 180; easing.type: Easing.OutCubic }
            }
        }
        // 置顶像别在信封上的一枚小图钉：只占头像左上角，不抢未读与名字的位置
        Rectangle {
            visible: model.pinned && !conversationList.compactIndex
            x: convAvatar.x - 3
            y: convAvatar.y - 3
            width: 16
            height: 16
            radius: 8
            color: Theme.panelBg
            border.width: 1
            border.color: Theme.line
            AppIcon {
                anchors.centerIn: parent
                name: "pin"
                size: 10
                color: Theme.primary
            }
        }
        Column {
            anchors.left: convAvatar.right
            anchors.leftMargin: 12
            // 选中卡片左右各内缩 10，文字再留 14，避免贴住卡片描边
            width: Math.max(0, parent.width - (convAvatar.x + convAvatar.width + 12) - 24)
            anchors.verticalCenter: parent.verticalCenter
            spacing: 6
            opacity: conversationList.compactIndex ? 0 : 1 // 索引栏收起时先淡出文字。
            // 收起时留到动画结束再隐藏，文字才有时间淡出
            visible: !conversationList.compactIndex || conversationList.indexAnimating
            Behavior on opacity { NumberAnimation { duration: conversationList.indexDragging ? 0 : 160 } }

            Item {
                width: parent.width
                height: convName.implicitHeight

                Text {
                    id: convName
                    anchors.left: parent.left
                    anchors.right: convTime.left // 群标记占在名字与时间之间，名字先让位给这两个标记
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    text: model.displayName
                    textFormat: Text.PlainText
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fontBody
                    font.weight: convRow.chosen ? Font.Medium : Font.Normal
                    elide: Text.ElideRight
                }
                Text {
                    id: convTime
                    anchors.right: parent.right
                    anchors.baseline: convName.baseline
                    text: model.lastTime
                    textFormat: Text.PlainText
                    color: Theme.textHint
                    font.pixelSize: Theme.fontCaption
                    visible: text.length > 0
                    opacity: convRow.rowHovered ? 0 : 1
                    Behavior on opacity { NumberAnimation { duration: 100 } }
                }

                // 时间和菜单共用行尾位置。
                Rectangle {
                    id: convMore
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    width: 26
                    height: 26
                    radius: Theme.controlRadius
                    visible: !conversationList.compactIndex
                    opacity: convRow.rowHovered ? 1 : 0
                    color: "transparent"
                    Behavior on opacity { NumberAnimation { duration: 100 } }
                    AppIcon {
                        anchors.centerIn: parent
                        name: "more"
                        size: 15
                        color: Theme.textSecondary
                    }
                }
            }
            Row {
                width: parent.width
                spacing: 6
                Text {
                    id: draftLabel
                    visible: model.draft.length > 0
                    text: "草稿"
                    color: Theme.accent
                    font.pixelSize: Theme.fontSmall
                }
                Text {
                    width: Math.max(0, parent.width - (draftLabel.visible ? draftLabel.width + parent.spacing : 0))
                    text: {
                        if (draftLabel.visible)
                            return model.draft
                        const body = model.lastText.length > 0 ? model.lastText : "还没有消息"
                        const line = convRow.group && model.subtitle.length > 0
                            ? model.subtitle + " · " + body : body
                        return model.atMe ? "[有人@我] " + line : line
                    }
                    color: !draftLabel.visible && model.atMe ? Theme.accent : Theme.textSecondary
                    font.pixelSize: Theme.fontSmall
                    elide: Text.ElideRight
                    maximumLineCount: 1
                    textFormat: Text.PlainText
                }
            }
        }

        // 未读：免打扰的群只显示一个小圆点，不报数字（和微信一致）
        Rectangle {
            visible: model.unread > 0 && !model.muted
            x: convAvatar.x + convAvatar.width - 9
            y: convAvatar.y - 3
            width: Math.max(18, convUnread.implicitWidth + 10)
            height: 18
            radius: 9
            color: Theme.seal
            Text {
                id: convUnread
                anchors.centerIn: parent
                text: model.unread > 99 ? "99+" : model.unread
                color: Theme.onSeal
                font.pixelSize: Theme.fontCaption
            }
        }
        Rectangle {
            visible: model.unread > 0 && model.muted
            x: convAvatar.x + convAvatar.width - 7
            y: convAvatar.y
            width: 8
            height: 8
            radius: 4
            color: Theme.seal
        }
        MouseArea {
            id: convArea
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: (mouse) => {
                convRow.forceActiveFocus(Qt.MouseFocusReason)
                // 行尾 40px 是「…」槽位：点这里开菜单，点其他位置开会话
                if (!conversationList.compactIndex && mouse.x >= convRow.width - 40) {
                    const point = convRow.mapToItem(conversationList, mouse.x, mouse.y)
                    convRow.openMenu(point.x - 126, point.y + 8)
                    return
                }
                convRow.activate(true)
            }
        }

        // 折叠态只有头像，名字用悬停提示补回来
        AppToolTip {
            text: model.displayName
            hovered: conversationList.compactIndex && convArea.containsMouse
        }

        // 键盘也能打开同一张菜单：Shift+F10 或菜单键
        Keys.onPressed: (event) => {
            if (event.key === Qt.Key_Menu
                || (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier))) {
                const point = convRow.mapToItem(conversationList, 0, 0)
                convRow.openMenu(point.x + 48, point.y + 40)
                event.accepted = true // 由当前控件消费这个输入事件。
            }
        }
    }
}
