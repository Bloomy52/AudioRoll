import QtQuick
import AudioRoll

// Mirrored amplitude bars; click or drag to seek. The bright copy is revealed up to the playhead.
Item {
    id: root
    property var peaks: []
    property real duration: 0
    property real position: 0
    property bool hasLoop: false
    property real loopStart: 0
    property real loopEnd: 0
    property color tintA: Theme.accent
    property color tintB: Theme.violet
    signal seekRequested(real seconds)
    // A scrub is one gesture: the owner can pause for its duration instead of restarting playback per move.
    signal scrubStarted
    signal scrubEnded

    readonly property real progress: duration > 0 ? Math.min(1, position / duration) : 0

    component Bars: Canvas {
        id: canvas
        property bool lit: false
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            const n = root.peaks.length
            if (n === 0) return
            const step = width / n
            const mid = height / 2
            const g = ctx.createLinearGradient(0, 0, width, 0)
            g.addColorStop(0, lit ? root.tintA : Qt.rgba(root.tintA.r, root.tintA.g, root.tintA.b, 0.28))
            g.addColorStop(1, lit ? root.tintB : Qt.rgba(root.tintB.r, root.tintB.g, root.tintB.b, 0.28))
            ctx.fillStyle = g
            const barWidth = Math.max(1, step - 1)
            for (let i = 0; i < n; ++i) {
                const h = Math.max(1.5, Math.pow(root.peaks[i], 0.8) * (height - 6))
                ctx.fillRect(i * step, mid - h / 2, barWidth, h)
            }
        }
        Connections {
            target: root
            function onPeaksChanged() { canvas.requestPaint() }
        }
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
    }

    Rectangle {
        anchors.fill: parent
        radius: Theme.radius
        color: Theme.bgDeep
        border.color: Theme.stroke
    }
    Item {
        anchors.fill: parent
        anchors.margins: 6
        clip: true
        Rectangle {
            visible: root.hasLoop && root.duration > 0
            x: parent.width * root.loopStart / root.duration
            width: parent.width * (root.loopEnd - root.loopStart) / root.duration
            height: parent.height
            color: "#18ffd166"
            Rectangle { width: 2; height: parent.height; color: Theme.gold }
            Rectangle { width: 2; height: parent.height; color: Theme.gold; anchors.right: parent.right }
        }
        Bars { lit: false; width: parent.width; height: parent.height }
        Item {
            width: parent.width * root.progress
            height: parent.height
            clip: true
            Bars { lit: true; width: root.width - 12; height: parent.height }
        }
        Rectangle {
            visible: root.duration > 0
            x: parent.width * root.progress - 1
            width: 2
            height: parent.height
            color: "white"
            opacity: 0.9
        }
    }
    MouseArea {
        anchors.fill: parent
        cursorShape: Qt.PointingHandCursor
        function seek(mouse) {
            root.seekRequested(Math.max(0, Math.min(1, (mouse.x - 6) / (width - 12))) * root.duration)
        }
        onPressed: mouse => { root.scrubStarted(); seek(mouse) }
        onReleased: root.scrubEnded()
        onCanceled: root.scrubEnded()
        onPositionChanged: mouse => { if (pressed) seek(mouse) }
    }
}
