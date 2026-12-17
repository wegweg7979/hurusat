import QtQuick

// Interactive multiband display: live in/out spectrum, band regions coloured
// by style family, draggable crossover lines. Click a band to select it.
Item {
    id: root
    objectName: "satCanvas"
    property var sat
    property int dragSplit: -1

    readonly property real fMin: 20.0
    readonly property real fMax: 20000.0
    readonly property real dbTop: 6.0
    readonly property real dbBot: -96.0

    function xOf(f) {
        return width * Math.log(Math.max(f, fMin) / fMin) / Math.log(fMax / fMin)
    }
    function fOf(x) {
        return fMin * Math.pow(fMax / fMin, Math.max(0, Math.min(1, x / width)))
    }
    function yOf(db) {
        return height * (dbTop - db) / (dbTop - dbBot)
    }
    function styleColor(style) {
        if (style === 0) return theme.muted
        if (style === 1 || style === 2) return theme.accent
        if (style === 3 || style === 4) return theme.green
        if (style === 5 || style === 6) return theme.red
        if (style === 7 || style === 8) return theme.yellow
        return theme.red
    }

    Rectangle { anchors.fill: parent; color: theme.darkBackground; border.color: theme.lighterBackground; border.width: 1 }

    Canvas {
        id: canvas
        anchors.fill: parent
        anchors.margins: 1
        clip: true

        onPaint: {
            const ctx = getContext("2d")
            ctx.reset()
            const w = width, h = height
            if (w <= 0 || h <= 0 || !root.sat) return

            // ---- grid ----
            ctx.lineWidth = 1
            ctx.strokeStyle = theme.lighterBackground
            const freqs = [50, 100, 200, 500, 1000, 2000, 5000, 10000]
            for (let i = 0; i < freqs.length; ++i) {
                const x = root.xOf(freqs[i])
                ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.stroke()
            }
            const dbs = [0, -12, -24, -48, -72]
            for (let i = 0; i < dbs.length; ++i) {
                const y = root.yOf(dbs[i])
                ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke()
            }
            ctx.fillStyle = theme.muted
            ctx.font = "10px sans-serif"
            ctx.textAlign = "left"
            for (let i = 0; i < freqs.length; ++i) {
                const f = freqs[i]
                const label = f >= 1000 ? (f / 1000) + "k" : "" + f
                ctx.fillText(label, root.xOf(f) + 3, h - 4)
            }

            // ---- band regions ----
            const bands = root.sat.bands
            for (let b = 0; b < bands.length; ++b) {
                const band = bands[b]
                const x0 = root.xOf(band.lo), x1 = root.xOf(band.hi)
                ctx.globalAlpha = (b === root.sat.selected) ? 0.16 : 0.055
                ctx.fillStyle = root.styleColor(band.style)
                ctx.fillRect(x0, 0, x1 - x0, h)
                ctx.globalAlpha = 1
                ctx.fillStyle = root.styleColor(band.style)
                ctx.font = "10px sans-serif"
                ctx.textAlign = "center"
                const cx = (x0 + x1) / 2
                if (x1 - x0 > 46) {
                    ctx.fillText("" + (b + 1), cx - 18, 14)
                    ctx.fillText(band.styleName, cx + 8, 14)
                } else if (x1 - x0 > 16) {
                    ctx.fillText("" + (b + 1), cx, 14)
                }
                // solo marker
                if (root.sat.solo === b) {
                    ctx.fillStyle = theme.yellow
                    ctx.beginPath()
                    ctx.moveTo(cx - 4, h - 22); ctx.lineTo(cx + 4, h - 22); ctx.lineTo(cx, h - 14)
                    ctx.closePath(); ctx.fill()
                }
            }

            // ---- spectrum ----
            const specIn = root.sat.spectrumIn
            const specOut = root.sat.spectrumOut
            const n = specIn.length
            const xAt = function(i) { return w * Math.log(root.sat.binFreq(i)) }
            if (n > 0) {
                ctx.globalAlpha = 0.55
                ctx.strokeStyle = theme.muted
                ctx.lineWidth = 1
                ctx.beginPath()
                for (let i = 0; i < n; ++i) {
                    const x = root.xOf(root.sat.binFreq(i))
                    const y = root.yOf(specIn[i])
                    if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y)
                }
                ctx.stroke()
                ctx.globalAlpha = 1
                ctx.strokeStyle = theme.accent
                ctx.lineWidth = 1.5
                ctx.beginPath()
                for (let i = 0; i < n; ++i) {
                    const x = root.xOf(root.sat.binFreq(i))
                    const y = root.yOf(specOut[i])
                    if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y)
                }
                ctx.stroke()
            }

            // ---- crossover handles ----
            const cross = root.sat.cross
            for (let s = 0; s < root.sat.bandCount - 1; ++s) {
                const x = root.xOf(cross[s])
                const active = root.dragSplit === s
                const handle = root.dragSplit >= 0
                    ? (active ? theme.accent : theme.muted)
                    : theme.foreground
                ctx.strokeStyle = active ? theme.accent : theme.lighterBackground
                ctx.lineWidth = active ? 2 : 1
                ctx.beginPath(); ctx.moveTo(x, 0); ctx.lineTo(x, h); ctx.stroke()
                ctx.fillStyle = handle
                ctx.fillRect(x - 4, h * 0.5 - 14, 8, 28)
                ctx.fillStyle = theme.darkBackground
                ctx.fillRect(x - 1, h * 0.5 - 8, 2, 16)
                ctx.fillStyle = theme.muted
                ctx.font = "10px monospace"
                ctx.textAlign = "center"
                ctx.fillText(Math.round(cross[s]) + " Hz", x, h * 0.5 - 18)
            }
        }

        Connections {
            target: root.sat
            function onParamsChanged() { canvas.requestPaint() }
            function onSpectrumChanged() { canvas.requestPaint() }
            function onSelectedChanged() { canvas.requestPaint() }
        }
        onWidthChanged: canvas.requestPaint()
        onHeightChanged: canvas.requestPaint()
    }

    MouseArea {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.CrossCursor

        onPressed: function(mouse) {
            if (!root.sat) return
            const cross = root.sat.cross
            for (let s = 0; s < root.sat.bandCount - 1; ++s) {
                if (Math.abs(mouse.x - root.xOf(cross[s])) <= 10) {
                    root.dragSplit = s
                    root.sat.beginEdit()
                    return
                }
            }
            const f = root.fOf(mouse.x)
            const bands = root.sat.bands
            for (let b = 0; b < bands.length; ++b) {
                if (f >= bands[b].lo && (f < bands[b].hi || b === bands.length - 1)) {
                    root.sat.setSelected(b)
                    return
                }
            }
        }
        onPositionChanged: function(mouse) {
            if (root.dragSplit < 0 || !pressed) return
            root.sat.setCross(root.dragSplit, root.fOf(mouse.x))
        }
        onReleased: {
            if (root.dragSplit >= 0) {
                root.sat.endEdit()
                root.dragSplit = -1
            }
        }
    }
}
