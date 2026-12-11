import QtQuick
import AudioRoll

// Octave names on the C keys of a roll's keyboard.
Repeater {
    id: root
    required property var roll

    model: Math.max(0, Math.floor((roll.lastKey - roll.firstKey) / 12) + 1)
    delegate: Text {
        required property int index
        readonly property int key: root.roll.firstKey + index * 12
        x: root.roll.keyX(key) + (root.roll.whiteKeyWidth - width) / 2
        y: root.roll.height - height - 6
        visible: root.roll.whiteKeyWidth >= 10
        text: "C" + (Math.floor(key / 12) - 1)
        color: "#6f68a8"
        font.pixelSize: Math.min(10, root.roll.whiteKeyWidth * 0.62)
        font.weight: Font.DemiBold
    }
}
