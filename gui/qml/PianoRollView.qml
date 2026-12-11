import QtQuick
import QtQuick.Controls.Basic as C
import QtQuick.Layouts
import AudioRoll

// The piano roll with its track legend, zoom controls and playhead.
Item {
    id: root
    required property Studio studio
    property int hidden: 0
    property string shownKey: ""

    Connections {
        target: root.studio
        function onCurrentChanged() {
            // Scenes reuse IDs, so a sound is known by both.
            const key = root.studio.currentScene + ":" + root.studio.currentId
            if (key !== root.shownKey) {
                root.shownKey = key
                root.hidden = 0
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Flow {
                Layout.fillWidth: true
                spacing: 6
                Repeater {
                    model: root.studio.tracks
                    delegate: Rectangle {
                        id: chip
                        required property var modelData
                        readonly property bool off: (root.hidden >> modelData.track) & 1
                        readonly property color tint: root.studio.trackColor(modelData.track)
                        width: label.implicitWidth + 32
                        height: 26
                        radius: 13
                        activeFocusOnTab: true
                        Accessible.role: Accessible.CheckBox
                        Accessible.name: "Track " + (modelData.track + 1)
                        Accessible.checkable: true
                        Accessible.checked: !off
                        Accessible.onToggleAction: toggle()
                        Accessible.onPressAction: toggle()
                        Keys.onSpacePressed: toggle()
                        Keys.onReturnPressed: toggle()
                        function toggle() { root.hidden = root.hidden ^ (1 << modelData.track) }
                        color: off ? "transparent" : Qt.rgba(tint.r, tint.g, tint.b, 0.16)
                        border.color: activeFocus ? Theme.cyan : off ? Theme.stroke : Qt.rgba(tint.r, tint.g, tint.b, 0.7)
                        Rectangle {
                            x: 10
                            anchors.verticalCenter: parent.verticalCenter
                            width: 8
                            height: 8
                            radius: 4
                            color: chip.off ? Theme.textFaint : chip.tint
                        }
                        Text {
                            id: label
                            x: 24
                            anchors.verticalCenter: parent.verticalCenter
                            text: chip.modelData.track + 1
                            color: chip.off ? Theme.textFaint : Theme.text
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                        }
                        HoverHandler { id: chipHover }
                        C.ToolTip.visible: chipHover.hovered
                        C.ToolTip.text: "Track " + (chip.modelData.track + 1) + " · " + chip.modelData.notes + " notes — click to show or hide"
                        TapHandler { onTapped: chip.toggle() }
                    }
                }
            }
        }

        Item {
            id: frame
            Layout.fillWidth: true
            Layout.fillHeight: true

            RollFrame {
                anchors.fill: parent
                PianoRoll {
                    id: roll
                    anchors.fill: parent
                    studio: root.studio
                    hiddenTracks: root.hidden
                    TapHandler { onDoubleTapped: roll.fallSeconds = 1.0 }
                }
                KeyLabels { roll: roll }
            }

            Rectangle {
                visible: roll.hoverText.length > 0
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.margins: 12
                width: hoverLabel.implicitWidth + 20
                height: 28
                radius: 14
                color: "#e60d0b1e"
                border.color: Theme.violet
                Text {
                    id: hoverLabel
                    anchors.centerIn: parent
                    text: roll.hoverText
                    color: Theme.text
                    font.pixelSize: 12
                }
            }
            Text {
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 12
                text: Math.round(roll.fallSeconds * 1000) + " ms ahead · scroll to zoom · drag to scrub · double-click to reset"
                color: Theme.textFaint
                font.pixelSize: 11
                opacity: frameHover.hovered ? 1 : 0.55
                Behavior on opacity { NumberAnimation { duration: 180 } }
            }
            HoverHandler { id: frameHover }
        }
    }
}
