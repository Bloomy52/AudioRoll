import QtQuick
import AudioRoll

// What the video exporter films: a roll on the app's dark backdrop, without the window around it. It is not shown
// on screen; the exporter renders it offscreen and sets `time` for every frame.
Item {
    id: root
    required property Studio studio
    required property bool sequence
    property double time: 0
    property double fallSeconds: 1.2
    property bool percussion: true
    property bool contours: true
    property string title

    Rectangle {
        anchors.fill: parent
        color: "#0b0919"
    }

    // Only the roll for this kind of sound is made: a hidden one would still be rebuilt for every frame.
    Loader {
        anchors.fill: parent
        sourceComponent: root.sequence ? pianoRoll : spectrumRoll
    }
    Component {
        id: pianoRoll
        Item {
            PianoRoll {
                id: notes
                anchors.fill: parent
                studio: root.studio
                fixedTime: root.time
                fallSeconds: root.fallSeconds
            }
            KeyLabels { roll: notes }
        }
    }
    Component {
        id: spectrumRoll
        Item {
            SpectrumRoll {
                id: spectrum
                anchors.fill: parent
                studio: root.studio
                fixedTime: root.time
                fallSeconds: root.fallSeconds
                showPercussion: root.percussion
                showContours: root.contours
            }
            KeyLabels { roll: spectrum }
        }
    }

    Text {
        x: root.height * 0.03
        y: root.height * 0.025
        visible: root.title.length > 0
        text: root.title
        textFormat: Text.PlainText
        color: Theme.textDim
        font.pixelSize: Math.round(root.height / 38)
        font.weight: Font.DemiBold
    }
}
