import QtQuick
import QtQuick.Controls
import YunJian

// 联系人行打开资料。再次选择当前行时退出选中，让右侧回到占位。

ListView {
    id: friendsList

    required property ChatBridge controller
    property bool compactIndex: false
    property bool indexAnimating: false
    property bool indexDragging: false
    property int visiblePane: ChatBridge.EmptyPane

    property bool newFriendEntryVisible: false
    readonly property int friendCount: controller.friends.totalCount
    readonly property int visibleFriendCount: controller.friends.count
    readonly property int pendingCount: controller.applies.pendingCount
    signal searchFocusRequested()

    // 方向键移动联系人焦点，回车打开资料页。
    function step(delta) {
        const count = friendsList.controller.friends.count
        if (count <= 0)
            return
        const base = friendsList.currentIndex < 0 ? (delta > 0 ? -1 : 0)
                                                  : friendsList.currentIndex
        const next = Math.max(0, Math.min(count - 1, base + delta))
        friendsList.currentIndex = next
        friendsList.positionViewAtIndex(next, ListView.Contain)
        Qt.callLater(function() {
            if (friendsList.currentItem)
                friendsList.currentItem.forceActiveFocus()
        })
    }

    clip: true
    model: friendsList.controller.friends
    spacing: 2
    boundsBehavior: Flickable.StopAtBounds
    activeFocusOnTab: true
    Keys.onDownPressed: (event) => {
        friendsList.step(1);
        event.accepted = true
    }
    Keys.onUpPressed: (event) => {
        friendsList.step(-1);
        event.accepted = true
    }

    // 联系人列表顶部固定「新的朋友」；没有好友但有申请时只显示这一行
    header: Item {
        width: friendsList.width
        height: friendsList.newFriendEntryVisible ? (friendsList.friendCount > 0 ? 96 : 72) : 0
        visible: friendsList.newFriendEntryVisible

        Rectangle {
            id: newFriendButton
            x: 8
            width: parent.width - 16
            height: 62
            radius: Theme.panelRadius
            color: friendsList.visiblePane === ChatBridge.ApplyFriendPage ? Theme.selected
                   : (newFriendArea.containsMouse || activeFocus ? Theme.panelAlt : "transparent")
            border.width: 1
            border.color: activeFocus ? Theme.primary : "transparent"
            activeFocusOnTab: visible
            Accessible.role: Accessible.Button
            Accessible.name: friendsList.pendingCount > 0
                ? "新的朋友，" + friendsList.pendingCount + " 条申请待处理" : "新的朋友"
            Accessible.onPressAction: friendsList.controller.openApplyList()
            Keys.onSpacePressed: friendsList.controller.openApplyList()
            Keys.onReturnPressed: friendsList.controller.openApplyList()
            Keys.onEnterPressed: friendsList.controller.openApplyList()
            onActiveFocusChanged: if (activeFocus) friendsList.positionViewAtBeginning()
            Rectangle {
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                width: 36
                height: 36
                radius: 9
                color: Theme.primarySoft
                AppIcon {
                    anchors.centerIn: parent
                    name: "mail"
                    size: 19
                    color: Theme.primary
                }
            }
            Column {
                x: 60
                width: parent.width - 60 - 38
                anchors.verticalCenter: parent.verticalCenter
                spacing: 3
                Text {
                    width: parent.width
                    text: "新的朋友"
                    textFormat: Text.PlainText
                    font.pixelSize: Theme.fontBody
                    color: Theme.textPrimary
                    elide: Text.ElideRight
                }
                Text {
                    width: parent.width
                    visible: friendsList.pendingCount > 0
                    text: friendsList.pendingCount + " 条申请待处理"
                    textFormat: Text.PlainText
                    font.pixelSize: Theme.fontCaption
                    color: Theme.textSecondary
                    elide: Text.ElideRight
                }
            }
            Rectangle {
                visible: friendsList.pendingCount > 0
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(18, pendingLabel.implicitWidth + 10)
                height: 18
                radius: 9
                color: Theme.accent
                Text {
                    id: pendingLabel
                    anchors.centerIn: parent
                    text: friendsList.pendingCount
                    font.pixelSize: Theme.fontCaption
                    color: Theme.onSeal
                }
            }
            MouseArea {
                id: newFriendArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    newFriendButton.forceActiveFocus(Qt.MouseFocusReason)
                    friendsList.controller.openApplyList()
                }
            }
        }
        Text {
            x: 20
            y: 74
            visible: friendsList.friendCount > 0
            // 筛选时标题直接说明当前分组与命中数量，避免"全部"与结果不符
            text: friendsList.controller.tagFilter.length > 0
                ? "「" + friendsList.controller.tagFilter + "」· " + friendsList.visibleFriendCount + " 位"
                : "全部联系人"
            textFormat: Text.PlainText
            font.pixelSize: Theme.fontCaption
            color: Theme.textHint
        }
    }

    // 联系人行：只负责打开资料页，最后一条消息与未读属于会话列表
    delegate: Item {
        id: friendRow
        width: friendsList.width
        height: friendsList.compactIndex ? 56 : Theme.listRowHeight
        readonly property bool chosen: friendsList.visiblePane === ChatBridge.FriendInfoPage
            && friendsList.controller.profile.uid === model.uid
        activeFocusOnTab: true
        Accessible.role: Accessible.Button
        Accessible.name: model.displayName
        Accessible.onPressAction: activate()
        Keys.onSpacePressed: activate()
        Keys.onReturnPressed: activate()
        Keys.onEnterPressed: activate()
        Keys.onDownPressed: (event) => {
            friendsList.step(1);
            event.accepted = true
        }
        Keys.onUpPressed: (event) => {
            friendsList.step(-1);
            event.accepted = true
        }
        // Esc 结束当前输入或选中状态，交给调用方恢复焦点。
        Keys.onEscapePressed: (event) => {
            friendsList.searchFocusRequested();
            event.accepted = true
        }
        onActiveFocusChanged: {
            // 键盘焦点进入时同步当前选中控件与列表位置。
            if (activeFocus)
                friendsList.positionViewAtIndex(index, ListView.Contain)
        }

        function activate() {
            friendsList.currentIndex = index
            // 已经停在这位好友的资料页：再点一次回到空态，和会话列表同一套手感
            if (friendsList.visiblePane === ChatBridge.FriendInfoPage
                    && friendsList.controller.profile.uid === model.uid) {
                friendsList.controller.clearContactSelection()
                return
            }
            friendsList.controller.openProfile(model.uid)
        }

        // 联系人行不再挂右键菜单：点击就是看资料，删除好友只在资料页里做，
        // 避免在一张每天要扫很多遍的列表里出现不可逆操作

        Rectangle {
            x: 8
            y: friendsList.compactIndex ? 4 : 2
            width: friendsList.compactIndex ? friendRow.width - 16 : parent.width - 16
            height: friendsList.compactIndex ? 48 : parent.height - 4
            radius: Theme.panelRadius
            color: friendRow.chosen ? Theme.panelBg : "transparent"
            border.width: friendRow.chosen ? 1 : 0
            border.color: Theme.line

            // 悬停用一层纸色叠在卡上：透明直接插值到纸色会先闪一层灰
            Rectangle {
                anchors.fill: parent
                radius: parent.radius
                color: Theme.selected
                opacity: !friendRow.chosen && (friendArea.containsMouse || friendRow.activeFocus) ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: 120 } }
            }

            Rectangle {
                visible: friendRow.chosen && !friendsList.compactIndex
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
            id: friendAvatar
            x: friendsList.compactIndex ? (parent.width - width) / 2 : 20
            width: 40
            height: 40
            radius: 10
            anchors.verticalCenter: parent.verticalCenter
            source: model.icon
            name: model.displayName
            Behavior on x {
                NumberAnimation { duration: friendsList.indexDragging ? 0 : 180; easing.type: Easing.OutCubic }
            }
        }
        Column {
            anchors.left: friendAvatar.right
            anchors.leftMargin: 12
            width: Math.max(0, parent.width - (friendAvatar.x + friendAvatar.width + 12) - 24)
            anchors.verticalCenter: parent.verticalCenter
            spacing: 4
            opacity: friendsList.compactIndex ? 0 : 1
            // 收起时留到动画结束再隐藏，文字才有时间淡出
            visible: !friendsList.compactIndex || friendsList.indexAnimating
            Behavior on opacity { NumberAnimation { duration: friendsList.indexDragging ? 0 : 160 } }

            Text {
                width: parent.width
                text: model.displayName
                textFormat: Text.PlainText
                color: Theme.textPrimary
                font.pixelSize: Theme.fontBody
                font.weight: friendRow.chosen ? Font.Medium : Font.Normal
                elide: Text.ElideRight
            }
            // 联系人摘要优先显示标签，其次个性签名；都没有就不占位
            Text {
                width: parent.width
                visible: text.length > 0
                text: model.tags.length > 0 ? model.tags.join(" · ") : model.desc
                textFormat: Text.PlainText
                color: Theme.textSecondary
                font.pixelSize: Theme.fontSmall
                elide: Text.ElideRight
                maximumLineCount: 1
            }
        }
        MouseArea {
            id: friendArea
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                friendRow.forceActiveFocus(Qt.MouseFocusReason)
                friendRow.activate()
            }
        }

        // 折叠态只有头像，名字用悬停提示补回来
        AppToolTip {
            text: model.displayName
            hovered: friendsList.compactIndex && friendArea.containsMouse
        }
    }
}
