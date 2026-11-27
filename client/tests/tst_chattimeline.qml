import QtQuick
import QtTest
import "../qml/chat" as Chat

Item {
    width: 600
    height: 420

    ListModel { id: messages }

    Chat.ChatTimeline {
        id: timeline
        anchors.fill: parent
        model: messages
        header: Item { width: timeline.width; height: 24 }
        footer: Item { width: timeline.width; height: 18 }
        delegate: Rectangle {
            width: timeline.width
            height: 25 + (model.serial % 7) * 11
            property int serial: model.serial
        }
        onPageRequested: (older) => {
            test.requests++
            if (older) {
                for (let i = 0; i < 20; ++i)
                    messages.insert(i, { serial: i })
                hasOlder = false
            } else {
                for (let i = 0; i < 20; ++i)
                    messages.append({ serial: 500 + i })
                hasNewer = false
            }
        }
    }

    TestCase {
        id: test
        name: "ChatTimeline"
        when: windowShown
        property int requests: 0

        function init() {
            timeline.hasOlder = false
            timeline.hasNewer = false
            messages.clear()
            requests = 0
            for (let i = 0; i < 80; ++i)
                messages.append({ serial: 100 + i })
            timeline.resetPosition()
            tryCompare(timeline, "following", true)
            tryVerify(() => timeline.atHistoryEnd())
        }

        function test_live_follow_then_wheel_away() {
            messages.append({serial: 180})
            tryVerify(() => timeline.atHistoryEnd())
            mouseWheel(timeline, 300, 100, 0, 120)
            tryCompare(timeline, "following", false)
            const y = timeline.contentY
            messages.append({serial: 181})
            tryCompare(timeline, "pendingNew", 1)
            wait(70)
            verify(timeline.contentY <= y + 2, "new message pulled the view to the bottom")
            timeline.followLatest()
            tryCompare(timeline, "readingLatest", true)
            tryCompare(timeline, "pendingNew", 0)
        }

        function test_prepend_preserves_anchor() {
            timeline.reveal(4)
            tryCompare(timeline, "following", false)
            timeline.forceLayout()
            tryVerify(() => timeline.itemAtIndex(4) !== null)
            const row = timeline.itemAtIndex(4)
            const previous = row.y - timeline.contentY
            timeline.hasOlder = true
            timeline.requestPage(true)
            compare(requests, 1)
            const same = timeline.itemAtIndex(24)
            compare(same.serial, 104)
            verify(Math.abs(same.y - timeline.contentY - previous) < 2,
                   "prepend shifted the visible anchor")
        }

        function test_search_does_not_pull_back() {
            timeline.hasNewer = true
            timeline.reveal(25)
            tryVerify(() => timeline.itemAtIndex(25) !== null)
            const y = timeline.contentY
            mouseWheel(timeline, 300, 100, 0, -240)
            tryVerify(() => timeline.contentY > y)
            wait(800)
            verify(timeline.contentY > y)
            compare(timeline.readingLatest, false)
            for (let i = 0; i < 60 && requests === 0; ++i)
                mouseWheel(timeline, 300, 100, 0, -360, Qt.NoButton, Qt.NoModifier, 20)
            tryCompare(test, "requests", 1)
            compare(timeline.hasNewer, false)
        }
    }
}
