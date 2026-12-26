import QtQuick

// Discrete rotary selector in the same visual language as Knob.qml: readable
// option labels above (clickable), a pointer dial, and a caption underneath.
Item {
    id: root
    property var options: []
    property int currentIndex: 0
    property string label: ""
    signal selected(int index)

    implicitWidth: options.length >= 4 ? 142 : 118
    implicitHeight: 118
    opacity: enabled ? 1 : 0.45

    function pick(i) {
        if (i < 0 || i >= options.length) return
        if (i !== currentIndex) root.selected(i)
    }

    Row {
        id: optionRow
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 16
        spacing: 2
        Repeater {
            model: root.options
            delegate: Text {
                objectName: root.objectName !== "" ? root.objectName + "Option" + index : ""
                width: (optionRow.width - optionRow.spacing * Math.max(0, root.options.length - 1))
                       / Math.max(1, root.options.length)
                height: 16
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                text: modelData
                font.family: theme.fontFamily
                font.pixelSize: 9
                font.bold: index === root.currentIndex
                color: index === root.currentIndex ? theme.accent : theme.muted
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.pick(index)
                }
            }
        }
    }

    Canvas {
        id: dial
        anchors.horizontalCenter: parent.horizontalCenter
        y: 20
        width: 62
        height: 62
        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const cx = width / 2, cy = height / 2, r = width / 2 - 6
            const n = Math.max(1, root.options.length)
            const start = (-135 - 90) * Math.PI / 180
            const end = (135 - 90) * Math.PI / 180
            const cur = start + (end - start) * (n > 1 ? root.currentIndex / (n - 1) : 0.5)
            ctx.lineWidth = 4
            ctx.lineCap = "round"
            ctx.strokeStyle = theme.lighterBackground
            ctx.beginPath(); ctx.arc(cx, cy, r - 4, start, end); ctx.stroke()
            ctx.strokeStyle = theme.accent
            /* Follow the ring to the selected detent (a chord from start to
             * cur cuts straight through the dial and looks like a stray
             * pointer). */
            if (cur > start + 1e-6) {
                ctx.beginPath(); ctx.arc(cx, cy, r - 4, start, cur); ctx.stroke()
            } else {
                ctx.beginPath()
                ctx.arc(cx + Math.cos(start) * (r - 4), cy + Math.sin(start) * (r - 4),
                        2.0, 0, Math.PI * 2)
                ctx.fillStyle = theme.accent
                ctx.fill()
            }
            // position dots
            for (let i = 0; i < n; ++i) {
                const a = start + (end - start) * (n > 1 ? i / (n - 1) : 0.5)
                ctx.fillStyle = i === root.currentIndex ? theme.accent : theme.muted
                ctx.beginPath()
                ctx.arc(cx + Math.cos(a) * (r + 3), cy + Math.sin(a) * (r + 3), i === root.currentIndex ? 2.6 : 1.6, 0, Math.PI * 2)
                ctx.fill()
            }
            ctx.strokeStyle = theme.brightForeground
            ctx.lineWidth = 2
            ctx.beginPath()
            ctx.moveTo(cx + Math.cos(cur) * 7, cy + Math.sin(cur) * 7)
            ctx.lineTo(cx + Math.cos(cur) * (r - 4), cy + Math.sin(cur) * (r - 4))
            ctx.stroke()
            ctx.fillStyle = theme.darkBackground
            ctx.beginPath(); ctx.arc(cx, cy, 6, 0, Math.PI * 2); ctx.fill()
            ctx.strokeStyle = theme.lighterBackground
            ctx.lineWidth = 1
            ctx.stroke()
        }
        Connections {
            target: root
            function onCurrentIndexChanged() { dial.requestPaint() }
            function onOptionsChanged() { dial.requestPaint() }
        }
        Connections {
            target: theme
            function onChanged() { dial.requestPaint() }
        }
        MouseArea {
            objectName: root.objectName !== "" ? root.objectName + "Dial" : ""
            anchors.fill: parent
            cursorShape: Qt.PointingHandCursor
            property real pressY: 0
            property int pressIndex: 0
            property bool dragged: false

            onPressed: function(mouse) {
                pressY = mouse.y
                pressIndex = root.currentIndex
                dragged = false
                mouse.accepted = true
            }
            onPositionChanged: function(mouse) {
                if (!pressed || root.options.length < 2) return
                const delta = pressY - mouse.y
                if (!dragged && Math.abs(delta) < 10) return
                const n = root.options.length
                let idx = (pressIndex + Math.round(delta / 26)) % n
                if (idx < 0) idx += n
                /* Only a drag that actually picked a new detent suppresses
                 * the release click; a sub-threshold wiggle falls through
                 * to the normal click-to-advance. */
                if (idx !== root.currentIndex) {
                    dragged = true
                    root.pick(idx)
                }
            }
            onClicked: {
                /* A drag already turned the selector; don't also advance it
                 * by one on the release click. */
                if (dragged) { dragged = false; return }
                if (root.options.length > 0)
                    root.pick((root.currentIndex + 1) % root.options.length)
            }
            onWheel: function(wheel) {
                if (root.options.length < 2 || wheel.angleDelta.y === 0) return
                wheel.accepted = true
                const d = wheel.angleDelta.y > 0 ? 1 : -1
                root.pick((root.currentIndex + d + root.options.length) % root.options.length)
            }
        }
    }

    Text {
        anchors.horizontalCenter: parent.horizontalCenter
        y: 86
        width: parent.width
        text: root.label
        horizontalAlignment: Text.AlignHCenter
        font.family: theme.fontFamily
        font.pixelSize: 11
        font.letterSpacing: 1.2
        color: theme.foreground
    }
}