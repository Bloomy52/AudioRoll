import QtQuick
import QtQuick.Shapes

// The window's icons, drawn as paths on a 24 x 24 grid. Symbol characters in a Text come from whatever font the
// system falls back to (some as colour emoji, some as specks), so they never match between macOS and Windows.
Item {
    id: root
    property string name
    property color color: "white"
    property real size: 16

    // "fill" is painted solid; "line" is stroked with round ends.
    readonly property var paths: ({
        "note": { fill: "M13 3 L19 5 V9 L15 7.7 V17.5 C15 19.7 12.8 21.5 10.2 21.5 C7.9 21.5 6 20.2 6 18.4 C6 16.4 8.1 14.7 10.7 14.7 C11.5 14.7 12.3 14.9 13 15.2 Z" },
        "notes": { fill: "M8 5 L21 2.500 V17 C21 18.700 19.200 20 17.200 20 C15.400 20 14 19 14 17.600 C14 16 15.700 14.700 17.700 14.700 C18.200 14.700 18.600 14.800 19 14.900 V8 L10 9.700 V19 C10 20.700 8.200 22 6.200 22 C4.400 22 3 21 3 19.600 C3 18 4.700 16.700 6.700 16.700 C7.200 16.700 7.600 16.800 8 16.900 Z" },
        "wave": { line: "M3 10 V14 M7.5 6 V18 M12 3 V21 M16.5 7 V17 M21 10 V14" },
        "play": { fill: "M7 4.5 L20 12 L7 19.5 Z", line: "M7 4.5 L20 12 L7 19.5 Z" },
        "pause": { fill: "M6 4.5 H10 V19.5 H6 Z M14 4.5 H18 V19.5 H14 Z", line: "M6 4.5 H10 V19.5 H6 Z M14 4.5 H18 V19.5 H14 Z" },
        "loop": { line: "M4 12 V10 C4 8 5.5 6.500 7.5 6.500 H19 M16 3 L19.500 6.500 L16 10 M20 12 V14 C20 16 18.500 17.500 16.500 17.500 H5 M8 14 L4.500 17.500 L8 21" },
        "volume": { fill: "M3 9 H7 L12 4.5 V19.5 L7 15 H3 Z", line: "M16 8.500 C18 10.500 18 13.500 16 15.500 M18.500 5.500 C22.200 9 22.200 15 18.500 18.500" },
        "mute": { fill: "M3 9 H7 L12 4.5 V19.5 L7 15 H3 Z", line: "M16 9 L22 15 M22 9 L16 15" },
        "folder": { line: "M3 6 H9 L11 8.500 H21 V19 H3 Z" },
        "grid": { line: "M4 4 H10 V10 H4 Z M14 4 H20 V10 H14 Z M4 14 H10 V20 H4 Z M14 14 H20 V20 H14 Z" },
        "eject": { fill: "M12 5 L19.500 13.500 H4.500 Z M4.500 17 H19.500 V19.500 H4.500 Z", line: "M12 5 L19.500 13.500 H4.500 Z" },
        "soundfont": { fill: "M12 8 L16 12 L12 16 L8 12 Z", line: "M12 3 L21 12 L12 21 L3 12 Z" },
        "warning": { line: "M12 3.500 L22 20.500 H2 Z M12 10 V14 M12 17.300 V17.400" },
        "chevron-down": { line: "M6 9 L12 15 L18 9" },
        "plus": { line: "M5 12 H19 M12 5 V19" },
        "minus": { line: "M5 12 H19" },
        "spatial": { fill: "M12 10.2 A1.8 1.8 0 1 0 12 13.8 A1.8 1.8 0 1 0 12 10.2 Z", line: "M7.5 16.5 A6.4 6.4 0 0 1 7.5 7.5 M16.5 7.5 A6.4 6.4 0 0 1 16.5 16.5 M4.5 19.5 A10.6 10.6 0 0 1 4.5 4.5 M19.5 4.5 A10.6 10.6 0 0 1 19.5 19.5" }
    })
    readonly property var path: paths[name] || ({})

    implicitWidth: size
    implicitHeight: size

    Shape {
        width: 24
        height: 24
        anchors.centerIn: parent
        scale: root.size / 24
        preferredRendererType: Shape.CurveRenderer

        ShapePath {
            fillColor: root.color
            strokeColor: "transparent"
            strokeWidth: -1
            PathSvg { path: root.path.fill || "" }
        }
        ShapePath {
            fillColor: "transparent"
            strokeColor: root.color
            strokeWidth: 2
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg { path: root.path.line || "" }
        }
    }
}
