import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Where one stick spent the last round, as a heat map inside the stick's
// circle: brighter means more time there. The resting center is left out.
ColumnLayout {
    id: heat
    property bool leftStick: true
    property string title
    spacing: 4
    Canvas {
        id: canvas
        // Canvases draw with theme colors, so they repaint on a theme switch.
        Connections { target: theme; function onChanged() { canvas.requestPaint() } }
        Connections {
            target: backend
            function onSessionChanged() { canvas.requestPaint() }
        }
        Layout.preferredWidth: 150
        Layout.preferredHeight: 150
        onPaint: {
            const ctx = getContext("2d")
            const cells = backend.sessionHeatmap(heat.leftStick)
            const n = Math.round(Math.sqrt(cells.length))
            const size = width / n
            const a = Qt.color(theme.accent)
            ctx.reset()
            ctx.save()
            ctx.beginPath()
            ctx.arc(width / 2, height / 2, width / 2 - 1, 0, Math.PI * 2)
            ctx.fillStyle = theme.sunken
            ctx.fill()
            ctx.clip()
            for (let i = 0; i < cells.length; ++i) {
                if (cells[i] <= 0)
                    continue
                ctx.fillStyle = Qt.rgba(a.r, a.g, a.b, 0.12 + 0.88 * cells[i])
                ctx.fillRect((i % n) * size, Math.floor(i / n) * size, size + 0.5, size + 0.5)
            }
            ctx.restore()
            ctx.strokeStyle = theme.line
            ctx.beginPath()
            ctx.arc(width / 2, height / 2, width / 2 - 1, 0, Math.PI * 2)
            ctx.stroke()
        }
    }
    Label {
        Layout.alignment: Qt.AlignHCenter
        text: heat.title
        color: theme.muted
        font.pixelSize: 12
    }
}
