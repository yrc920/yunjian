import QtQuick

MessageListView {
    id: view

    property bool hasOlder: false
    property bool hasNewer: false
    property bool following: false
    property int pendingNew: 0
    readonly property bool readingLatest: following && !hasNewer && interactive
    signal pageRequested(bool older)
    signal latestDisplayed(double messageId)

    // -2 表示贴底，非负数是待定位的行
    property int requestedPosition: -1
    property bool positioning: false
    property bool paging: false
    property real previousY: 0

    function followLatest() {
        requestedPosition = -2
        cancelFlick()
        pendingNew = 0
        Qt.callLater(applyPosition)
    }

    function resetPosition() {
        following = false
        followLatest()
    }

    function reveal(row) {
        requestedPosition = row
        cancelFlick()
        following = false
        pendingNew = 0
        Qt.callLater(applyPosition)
    }

    function openAtBookmark(row) {
        if (row < 0) {
            resetPosition()
            return
        }
        positioning = true
        forceLayout()
        positionViewAtEnd()
        forceLayout()
        const bookmark = itemAtIndex(row)
        const fits = bookmark && bookmark.y >= contentY
        positioning = false
        if (fits && !hasNewer)
            resetPosition()
        else
            reveal(row)
    }

    function applyPosition() {
        const position = requestedPosition
        requestedPosition = -1
        if (position === -1 && (!following || moving))
            return

        positioning = true
        forceLayout()
        if (position >= 0) {
            positionViewAtIndex(position, ListView.Center)
        } else {
            positionViewAtEnd()
            following = !hasNewer
        }
        previousY = contentY
        positioning = false
        reportLatestDisplayed()
    }

    function atHistoryEnd() {
        if (atYEnd || count === 0)
            return true
        const last = itemAtIndex(count - 1)
        return last !== null && last.y + last.height <= contentY + height + 2
    }

    function reportLatestDisplayed() {
        if (!readingLatest || !atHistoryEnd())
            return
        for (let row = count - 1; row >= 0; --row) {
            const item = itemAtIndex(row)
            if (!item)
                break
            if (item.anchorMessageId > 0) {
                latestDisplayed(item.anchorMessageId)
                break
            }
        }
    }

    function observeScroll() {
        const delta = contentY - previousY
        previousY = contentY
        if (positioning || paging || !interactive || !moving || delta === 0)
            return

        if (requestedPosition === -2 || requestedPosition >= 0)
            return
        const atEnd = atHistoryEnd()
        following = atEnd && !hasNewer
        if (following)
            pendingNew = 0

        // 分页由滚动方向触发。头部的坐标会随变高消息和前插行变化
        const top = headerItem ? headerItem.y : originY
        if ((delta < 0 && hasOlder && contentY - top < 120)
                || (delta > 0 && hasNewer && atEnd))
            Qt.callLater(requestPage, delta < 0)
    }

    function requestPage(older) {
        if (!interactive || positioning || paging || requestedPosition !== -1
                || (older ? !hasOlder : !hasNewer))
            return
        paging = true

        // 记录视口中的现有消息，前插后按同一行保留像素位置
        let anchor = null
        if (older) {
            for (let y = 0; y < height && !anchor; y += 8)
                anchor = itemAt(width / 2, contentY + y)
        }
        const offset = anchor ? anchor.y - contentY : 0
        const messageId = anchor && anchor.anchorMessageId ? anchor.anchorMessageId : 0
        pageRequested(older)
        forceLayout()
        if (messageId > 0 && model && model.rowForMessage) {
            const row = model.rowForMessage(messageId)
            if (row >= 0) {
                anchor = itemAtIndex(row)
                if (!anchor) {
                    positionViewAtIndex(row, ListView.Beginning)
                    forceLayout()
                    anchor = itemAtIndex(row)
                }
            }
        }
        if (anchor) {
            const drift = anchor.y - contentY - offset
            if (Math.abs(drift) > 0.5)
                contentY += drift
        }
        previousY = contentY
        paging = false
        if (!older && !hasNewer && atHistoryEnd()) {
            following = true
            pendingNew = 0
            reportLatestDisplayed()
        }
    }

    onContentYChanged: observeScroll()
    onContentHeightChanged: {
        if (following && !positioning && !paging)
            Qt.callLater(applyPosition)
    }
    onHeightChanged: if (following) Qt.callLater(applyPosition)
    onMovementEnded: {
        if (!positioning && !paging && requestedPosition === -1) {
            const atEnd = atHistoryEnd()
            following = atEnd && !hasNewer
            if (following)
                pendingNew = 0
            else if (interactive && atEnd && hasNewer)
                Qt.callLater(requestPage, false)
            reportLatestDisplayed()
        }
    }

    Connections {
        target: view.model
        function onRowsInserted(parent, first, last) {
            if (view.paging)
                return
            if (view.following)
                Qt.callLater(view.applyPosition)
            else if (first > 0 && !view.hasNewer)
                view.pendingNew += last - first + 1
        }
    }
}
