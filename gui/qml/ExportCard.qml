import QtQuick
import QtQuick.Layouts
import AudioRoll

Rectangle {
    id: root
    property string title
    property string blurb
    property string glyph
    property color tint: Theme.cyan
    property string lockedText
    property string actionText: "Export"
    property bool unlocked: true
    default property alias options: optionsColumn.data
    signal activated

    implicitHeight: body.implicitHeight + 28
    radius: Theme.radius
    color: Theme.panel
    border.color: unlocked ? Qt.rgba(tint.r, tint.g, tint.b, 0.45) : Theme.stroke

    ColumnLayout {
        id: body
        anchors.fill: parent
        anchors.margins: 14
        spacing: 10
        opacity: root.unlocked ? 1 : 0.45

        RowLayout {
            spacing: 10
            Rectangle {
                width: 34
                height: 34
                radius: 11
                color: Qt.rgba(root.tint.r, root.tint.g, root.tint.b, 0.16)
                Icon {
                    anchors.centerIn: parent
                    name: root.glyph
                    color: root.tint
                    size: 18
                }
            }
            Text {
                Layout.fillWidth: true
                text: root.title
                color: Theme.text
                font.pixelSize: 15
                font.weight: Font.Bold
            }
        }
        Text {
            Layout.fillWidth: true
            text: root.unlocked ? root.blurb : root.lockedText
            wrapMode: Text.WordWrap
            color: root.unlocked ? Theme.textDim : Theme.gold
            font.pixelSize: 12
        }
        ColumnLayout {
            id: optionsColumn
            Layout.fillWidth: true
            spacing: 8
            enabled: root.unlocked
        }
        PillButton {
            Layout.fillWidth: true
            text: root.actionText
            primary: root.unlocked
            enabled: root.unlocked
            onClicked: root.activated()
        }
    }
}
