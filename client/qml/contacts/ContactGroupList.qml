import QtQuick
import QtQuick.Controls
import YunJian

// 宽栏区分我管理和我加入的群，窄栏保留头像入口与同样的群资料动作。

ListView {
    id: groupsList
    signal groupChosen()

    required property ChatBridge controller
    property bool compactIndex: false
    property bool indexAnimating: false
    property bool indexDragging: false
    property int visiblePane: ChatBridge.EmptyPane

    function openFirstMatch() {
        // 回车时取搜索结果中的第一个群并打开资料。
        if (!controller || controller.groups.count <= 0)
            return
        const first = controller.groups.get(0)
        controller.openGroupInfoFor(first.threadId)
        groupChosen()
    }

    // 方向键跳过群组标题，回车打开当前群资料。
    function step(delta) {
        const total = groupRowsModel.count
        if (total <= 0)
            return
        let next = groupsList.currentIndex
        if (next < 0)
            next = delta > 0 ? -1 : total
        do {
            next += delta
        } while (next >= 0 && next < total && groupRowsModel.get(next).header)
        if (next < 0 || next >= total)
            return
        groupsList.currentIndex = next
        groupsList.positionViewAtIndex(next, ListView.Contain)
        Qt.callLater(function() {
            if (groupsList.currentItem)
                groupsList.currentItem.forceActiveFocus()
        })
    }

    // 群列表按“我管理的（群主/管理员）/ 我加入的”分两段，段标题可收起。
    // 用一份轻量 ListModel 拼出标题行 + 群行：群数量很少，整表重建比维护索引简单。
    property bool managedGroupsCollapsed: false
    property bool joinedGroupsCollapsed: false
    ListModel { id: groupRowsModel }

    function rebuildGroupRows() {
        groupRowsModel.clear()
        if (!groupsList.controller || !groupsList.controller.groups)
            return
        const managed = []
        const joined = []
        const count = groupsList.controller.groups.count
        for (let i = 0; i < count; ++i) {
            const row = groupsList.controller.groups.get(i)
            if (!row || row.name === undefined)
                continue
            const entry = {
                header: false,
                title: "",
                sectionCount: 0,
                sectionKey: "",
                collapsed: false,
                threadId: row.threadId,
                name: row.name,
                icon: row.icon,
                memberCount: row.memberCount,
                role: row.role,
                muted: row.muted
            }
            if (row.role >= 1)
                managed.push(entry)
            else
                joined.push(entry)
        }

        // 头像条放不下标题，直接平铺，顺序仍是“管理的在前”
        if (groupsList.compactIndex) {
            for (let i = 0; i < managed.length; ++i)
                groupRowsModel.append(managed[i])
            for (let i = 0; i < joined.length; ++i)
                groupRowsModel.append(joined[i])
            groupsList.currentIndex = -1
            return
        }

        function addSection(key, title, entries, collapsed) {
            // 把分组标题和群行按当前展开状态装入可见列表。
            if (entries.length === 0)
                return
            groupRowsModel.append({
                header: true,
                title: title,
                sectionCount: entries.length,
                sectionKey: key,
                collapsed: collapsed,
                threadId: 0,
                name: "",
                icon: "",
                memberCount: 0,
                role: 0,
                muted: false
            })
            if (collapsed)
                return
            for (let i = 0; i < entries.length; ++i)
                groupRowsModel.append(entries[i])
        }

        addSection("managed", "我管理的群", managed, groupsList.managedGroupsCollapsed)
        addSection("joined", "我加入的群", joined, groupsList.joinedGroupsCollapsed)
        groupsList.currentIndex = -1
    }

    function toggleGroupSection(key) {
        // 只切换该分组的展开状态，不清掉群的结果。
        if (key === "managed")
            groupsList.managedGroupsCollapsed = !groupsList.managedGroupsCollapsed
        else
            groupsList.joinedGroupsCollapsed = !groupsList.joinedGroupsCollapsed
        groupsList.rebuildGroupRows()
    }

    Connections {
        target: groupsList.controller ? groupsList.controller.groups : null
        function onCountChanged() { groupsList.rebuildGroupRows() }
        function onDataChanged() { groupsList.rebuildGroupRows() }
        function onModelReset() { groupsList.rebuildGroupRows() }
    }

    onCompactIndexChanged: Qt.callLater(rebuildGroupRows)
    Component.onCompleted: rebuildGroupRows()
    clip: true
    model: groupRowsModel
    spacing: 2
    boundsBehavior: Flickable.StopAtBounds
    activeFocusOnTab: true
    Keys.onDownPressed: (event) => {
        groupsList.step(1);
        event.accepted = true
    }
    Keys.onUpPressed: (event) => {
        groupsList.step(-1);
        event.accepted = true
    }

    delegate: Item {
        id: groupRow
        width: groupsList.width
        height: model.header ? 32 : (groupsList.compactIndex ? 56 : Theme.listRowHeight)
        readonly property bool chosen: !model.header
            && groupsList.visiblePane === ChatBridge.GroupInfoPage
            && groupsList.controller.groupInfoThreadId === model.threadId
        activeFocusOnTab: !model.header
        Accessible.role: model.header ? Accessible.Grouping : Accessible.Button
        Accessible.name: model.header ? model.title : model.name
        Accessible.onPressAction: if (!model.header) activate()
        Keys.onSpacePressed: if (!model.header) activate()
        Keys.onReturnPressed: if (!model.header) activate()
        Keys.onEnterPressed: if (!model.header) activate()
        Keys.onDownPressed: (event) => {
            groupsList.step(1);
            event.accepted = true
        }
        Keys.onUpPressed: (event) => {
            groupsList.step(-1);
            event.accepted = true
        }
        onActiveFocusChanged: {
            // 键盘焦点进入时同步当前选中控件与列表位置。
            if (activeFocus)
                groupsList.positionViewAtIndex(index, ListView.Contain)
        }

        function activate() {
            groupsList.currentIndex = index
            // 已经停在这个群的资料页：再点一次回到空态
            if (groupsList.visiblePane === ChatBridge.GroupInfoPage
                    && groupsList.controller.groupInfoThreadId === model.threadId) {
                groupsList.controller.clearContactSelection()
                return
            }
            groupsList.controller.openGroupInfoFor(model.threadId)
            groupsList.groupChosen()
        }

        // 段标题：只做收起/展开，不参与键盘跳行
        Item {
            anchors.fill: parent
            visible: model.header

            Rectangle {
                x: 8
                y: 2
                width: parent.width - 16
                height: parent.height - 4
                radius: 8
                color: sectionArea.containsMouse ? Theme.selected : "transparent"
            }
            Row {
                x: 20
                anchors.verticalCenter: parent.verticalCenter
                spacing: 6
                Text {
                    text: model.title
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontCaption
                    font.weight: Font.Medium
                }
                Text {
                    text: model.sectionCount
                    color: Theme.textHint
                    font.pixelSize: Theme.fontCaption
                }
            }
            AppIcon {
                anchors.right: parent.right
                anchors.rightMargin: 22
                anchors.verticalCenter: parent.verticalCenter
                name: "chevronDown"
                size: 12
                color: Theme.textHint
                rotation: model.collapsed ? -90 : 0
                Behavior on rotation { NumberAnimation { duration: 140 } }
            }
            MouseArea {
                id: sectionArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: groupsList.toggleGroupSection(model.sectionKey)
            }
        }

        // 群行
        Item {
            anchors.fill: parent
            visible: !model.header

            Rectangle {
                x: (parent.width - width) / 2
                y: groupsList.compactIndex ? 4 : 2
                width: groupsList.compactIndex ? Theme.compactIndexTileSize : parent.width - 16
                height: groupsList.compactIndex ? width : parent.height - 4
                radius: groupsList.compactIndex ? Theme.panelRadius : 10
                color: groupRow.chosen ? Theme.panelBg : "transparent"
                border.width: groupRow.chosen ? 1 : 0
                border.color: Theme.line

                // 悬停用一层纸色叠在卡上：透明直接插值到纸色会先闪一层灰
                Rectangle {
                    anchors.fill: parent
                    radius: parent.radius
                    color: Theme.selected
                    opacity: !groupRow.chosen && (groupArea.containsMouse || groupRow.activeFocus) ? 1 : 0
                    Behavior on opacity { NumberAnimation { duration: 120 } }
                }

                Rectangle {
                    visible: groupRow.chosen && !groupsList.compactIndex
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
                x: groupsList.compactIndex ? (parent.width - width) / 2 : 20
                width: 40
                height: 40
                radius: 10
                anchors.verticalCenter: parent.verticalCenter
                source: model.icon
                name: model.name
                group: true
            }

            Column {
                anchors.left: parent.left
                anchors.leftMargin: 72
                width: Math.max(0, parent.width - 72 - 24)
                anchors.verticalCenter: parent.verticalCenter
                spacing: 5
                opacity: groupsList.compactIndex ? 0 : 1
                // 收起时留到动画结束再隐藏，文字才有时间淡出
                visible: !groupsList.compactIndex || groupsList.indexAnimating
                Behavior on opacity { NumberAnimation { duration: groupsList.indexDragging ? 0 : 160 } }

                Text {
                    width: parent.width
                    text: model.name
                    textFormat: Text.PlainText
                    color: Theme.textPrimary
                    font.pixelSize: Theme.fontBody
                    font.weight: groupRow.chosen ? Font.Medium : Font.Normal
                    elide: Text.ElideRight
                }
                Text {
                    width: parent.width
                    text: model.memberCount + " 位成员"
                        + (model.role === 2 ? " · 群主" : model.role === 1 ? " · 管理员" : "")
                        + (model.muted ? " · 免打扰" : "")
                    textFormat: Text.PlainText
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontSmall
                    elide: Text.ElideRight
                }
            }

            MouseArea {
                id: groupArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    groupRow.forceActiveFocus(Qt.MouseFocusReason)
                    groupRow.activate()
                }
            }

            AppToolTip {
                text: model.name
                hovered: groupsList.compactIndex && groupArea.containsMouse
            }
        }
    }
}
