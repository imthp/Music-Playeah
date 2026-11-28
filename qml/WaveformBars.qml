import QtQuick
import MusicPlayeah

// The waveform progress bar (M10, D100): rounded vertical bars from `levels` (Waveforms.levels, 0..1), the played part
// in the accent colour, the rest in `restColor`. Drawn twice, once per colour, and the accent copy is clipped to
// `progress`, so playing on only moves a clip edge: the bars are painted again only when the levels, size or colours change.
Item {
    id: wave
    property var levels: []
    property real progress: 0
    property int barWidth: 2
    property int gap: 2
    property real minLevel: 0.08     // silence still shows a dot
    property color playedColor: Theme.accent
    property color restColor: Theme.track

    readonly property int bars: Math.max(1, Math.floor((width + gap) / (barWidth + gap)))

    // `bars` values from `levels`: each the loudest of the levels it covers.
    function sample() {
        const n = bars, src = levels || [], out = new Array(n);
        if (src.length === 0) { out.fill(0); return out; }
        for (let i = 0; i < n; ++i) {
            const a = Math.floor(i * src.length / n);
            const b = Math.max(a + 1, Math.floor((i + 1) * src.length / n));
            let m = 0;
            for (let j = a; j < b && j < src.length; ++j) m = Math.max(m, src[j]);
            out[i] = m;
        }
        return out;
    }
    property var heights: []
    function refresh() { heights = sample(); rest.requestPaint(); played.requestPaint(); }
    onLevelsChanged: refresh()
    onBarsChanged: refresh()
    onHeightChanged: refresh()
    onPlayedColorChanged: played.requestPaint()
    onRestColorChanged: rest.requestPaint()
    Component.onCompleted: refresh()

    component Bars: Canvas {
        property color color
        width: wave.width; height: wave.height
        renderStrategy: Canvas.Cooperative
        onPaint: {
            const ctx = getContext("2d");
            ctx.reset();
            ctx.fillStyle = color;
            const h = wave.heights, step = wave.barWidth + wave.gap, r = wave.barWidth / 2;
            for (let i = 0; i < h.length; ++i) {
                const bh = Math.max(wave.barWidth, Math.max(wave.minLevel, h[i]) * height);
                const x = i * step, y = (height - bh) / 2;
                ctx.beginPath();
                ctx.roundedRect(x, y, wave.barWidth, bh, r, r);
                ctx.fill();
            }
        }
    }

    Bars { id: rest; color: wave.restColor }
    Item {
        width: Math.round(wave.width * Math.max(0, Math.min(1, wave.progress)))
        height: wave.height
        clip: true
        Bars { id: played; color: wave.playedColor }
    }
}
