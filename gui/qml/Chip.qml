import QtQuick
import AudioRoll

Rectangle {
    id: root
    property string text
    property color tint: Theme.violet
    implicitWidth: label.implicitWidth + 22
    implicitHeight: 26
    radius: height / 2
    color: Qt.rgba(tint.r, tint.g, tint.b, 0.16)
    border.color: Qt.rgba(tint.r, tint.g, tint.b, 0.55)
    Text {
        id: label
        anchors.centerIn: parent
        text: root.text
        color: Qt.lighter(root.tint, 1.5)
        font.pixelSize: 12
        font.weight: Font.DemiBold
    }
}
