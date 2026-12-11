pragma Singleton
import QtQuick

QtObject {
    readonly property color bg: "#0a0818"
    readonly property color bgDeep: "#070612"
    readonly property color panel: "#14112b"
    readonly property color panelHi: "#1c1840"
    readonly property color glass: "#9a8cff14"
    readonly property color stroke: "#2d2760"
    readonly property color text: "#f1eeff"
    readonly property color textDim: "#9d97d6"
    readonly property color textFaint: "#6a64a3"
    readonly property color accent: "#ff4fa3"
    readonly property color violet: "#7c5cff"
    readonly property color cyan: "#4fe3ff"
    readonly property color gold: "#ffd166"
    readonly property color good: "#5dffb0"
    readonly property color bad: "#ff6b81"
    readonly property int radius: 14
    readonly property int gutter: 16

    // The window around the roll. The colours above still belong to the roll views and the video exporter.
    readonly property color ink: "#101a52"
    readonly property color surface: "#1c2a78"
    readonly property color control: "#2c3f9e"
    readonly property color controlHi: "#3a51bd"
    readonly property color divider: "#3a4cae"
    readonly property color fg: "#e4e8ff"
    readonly property color fgDim: "#b4bef0"
    readonly property color marigold: "#ffd15c"
    readonly property color coral: "#ff8a75"
    readonly property color aqua: "#6fe3d4"
    readonly property color mint: "#7ee8b0"
    readonly property color waveRest: "#4a5fc4"
    readonly property string bodyFont: "Figtree"
    readonly property string displayFont: "Bricolage Grotesque"

    function clock(seconds) {
        const total = Math.max(0, seconds)
        const m = Math.floor(total / 60)
        const s = total - m * 60
        return m + ":" + (s < 10 ? "0" : "") + s.toFixed(1)
    }

    function hz(rate) {
        return rate >= 1000 ? (rate / 1000).toFixed(rate % 1000 ? 2 : 0) + " kHz" : rate + " Hz"
    }
}
