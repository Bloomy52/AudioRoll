import QtQuick
import QtQuick.Controls.Basic as C
import QtQuick.Layouts
import AudioRoll

Rectangle {
    id: root
    required property Studio studio
    property bool spatialPanelOpen: false
    signal spatialPanelToggled
    implicitHeight: 72
    radius: 16
    color: Theme.surface
    opacity: studio.canPlay ? 1 : 0.55

    readonly property bool compact: width < 820

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 14
        anchors.rightMargin: 14
        spacing: root.compact ? 8 : 12

        Rectangle {
            implicitWidth: 40
            implicitHeight: 40
            radius: 20
            color: stopMouse.containsMouse ? Theme.controlHi : Theme.control
            border.color: Theme.fg
            border.width: activeFocus ? 2 : 0
            activeFocusOnTab: true
            Accessible.role: Accessible.Button
            Accessible.name: "Stop"
            Accessible.onPressAction: if (root.studio.canPlay) root.studio.stop()
            Keys.onSpacePressed: if (root.studio.canPlay) root.studio.stop()
            Keys.onReturnPressed: if (root.studio.canPlay) root.studio.stop()
            Rectangle { anchors.centerIn: parent; width: 12; height: 12; radius: 2; color: Theme.fg }
            MouseArea {
                id: stopMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: root.studio.canPlay
                cursorShape: Qt.PointingHandCursor
                onClicked: root.studio.stop()
            }
        }

        Rectangle {
            id: playButton
            implicitWidth: 52
            implicitHeight: 52
            radius: 26
            color: playMouse.containsMouse ? Qt.lighter(Theme.marigold, 1.08) : Theme.marigold
            border.color: Theme.fg
            border.width: activeFocus ? 2 : 0
            activeFocusOnTab: true
            Accessible.role: Accessible.Button
            Accessible.name: root.studio.playing ? "Pause" : "Play"
            Accessible.onPressAction: if (root.studio.canPlay) root.studio.togglePlay()
            Keys.onSpacePressed: if (root.studio.canPlay) root.studio.togglePlay()
            Keys.onReturnPressed: if (root.studio.canPlay) root.studio.togglePlay()
            Icon {
                anchors.centerIn: parent
                anchors.horizontalCenterOffset: root.studio.playing ? 0 : 1
                name: root.studio.playing ? "pause" : "play"
                color: Theme.ink
                size: 22
            }
            MouseArea {
                id: playMouse
                anchors.fill: parent
                hoverEnabled: true
                enabled: root.studio.canPlay
                cursorShape: Qt.PointingHandCursor
                onClicked: root.studio.togglePlay()
            }
        }

        // Fixed width and tabular figures, so the seek bar holds still while the time runs.
        Column {
            Layout.preferredWidth: 86
            UiText {
                text: Theme.clock(root.studio.position)
                font.family: Theme.displayFont
                font.pixelSize: 24
                font.weight: Font.DemiBold
                font.features: ({ "tnum": 1 })
            }
            UiText {
                text: "of " + Theme.clock(root.studio.duration)
                color: Theme.fgDim
                font.pixelSize: 12
                font.features: ({ "tnum": 1 })
            }
        }

        C.Slider {
            id: seek
            Layout.fillWidth: true
            Layout.minimumWidth: 64
            enabled: root.studio.canPlay && root.studio.duration > 0
            from: 0
            to: root.studio.duration > 0 ? root.studio.duration : 1
            value: root.studio.position
            property bool resumeAfterScrub: false
            onPressedChanged: {
                if (pressed) {
                    resumeAfterScrub = root.studio.playing
                    if (resumeAfterScrub) root.studio.pause()
                } else if (resumeAfterScrub) {
                    resumeAfterScrub = false
                    root.studio.play()
                }
            }
            onMoved: root.studio.seek(value)
            Accessible.name: "Seek"
            background: Rectangle {
                x: seek.leftPadding
                y: seek.topPadding + seek.availableHeight / 2 - height / 2
                width: seek.availableWidth
                height: 6
                radius: 3
                color: Theme.ink
                Rectangle {
                    width: seek.visualPosition * parent.width
                    height: parent.height
                    radius: 3
                    color: Theme.marigold
                }
            }
            handle: Rectangle {
                x: seek.leftPadding + seek.visualPosition * (seek.availableWidth - width)
                y: seek.topPadding + seek.availableHeight / 2 - height / 2
                width: 16
                height: 16
                radius: 8
                color: Theme.marigold
                border.color: Theme.fg
                border.width: seek.visualFocus ? 2 : 0
                visible: seek.enabled
            }
        }

        ToggleButton {
            text: "Loop"
            glyph: "loop"
            showText: !root.compact
            on: root.studio.repeat
            onClicked: root.studio.repeat = !root.studio.repeat
        }

        ToggleButton {
            visible: root.studio.spatialSupported
            text: "Spatial"
            glyph: "spatial"
            showText: !root.compact
            on: root.studio.spatialEnabled
            onClicked: root.studio.spatialEnabled = !root.studio.spatialEnabled
            tip: "Render 3D binaural spatial audio using macOS AVFoundation."
        }

        ToggleButton {
            visible: root.studio.spatialSupported
            text: "Stage"
            showText: !root.compact
            on: root.spatialPanelOpen
            onClicked: root.spatialPanelToggled()
            tip: "Open the 3D spatial soundstage and room acoustics controls."
        }

        ToggleButton {
            readonly property string signedGain: (root.studio.autoGainDb < 0 ? "−" : "+")
                                                 + Math.abs(root.studio.autoGainDb).toFixed(1) + " dB"
            visible: Math.abs(root.studio.autoGainDb) >= 0.05
            text: root.compact ? signedGain : "Auto volume " + signedGain
            name: "Auto volume"
            tip: "Auto volume adjusts playback by " + signedGain + ". Exports keep their original levels."
            on: root.studio.autoVolume
            onClicked: root.studio.autoVolume = !root.studio.autoVolume
        }

        Row {
            spacing: 8
            Icon {
                visible: !root.compact
                name: root.studio.volume > 0 ? "volume" : "mute"
                color: Theme.fgDim
                size: 18
                anchors.verticalCenter: parent.verticalCenter
            }
            C.Slider {
                id: volume
                width: root.compact ? 64 : 96
                anchors.verticalCenter: parent.verticalCenter
                from: 0
                to: 1
                value: root.studio.volume
                onMoved: root.studio.volume = value
                Accessible.name: "Volume"
                background: Rectangle {
                    x: volume.leftPadding
                    y: volume.topPadding + volume.availableHeight / 2 - height / 2
                    width: volume.availableWidth
                    height: 4
                    radius: 2
                    color: Theme.ink
                    Rectangle { width: volume.visualPosition * parent.width; height: parent.height; radius: 2; color: Theme.aqua }
                }
                handle: Rectangle {
                    x: volume.leftPadding + volume.visualPosition * (volume.availableWidth - width)
                    y: volume.topPadding + volume.availableHeight / 2 - height / 2
                    width: 12
                    height: 12
                    radius: 6
                    color: Theme.aqua
                    border.color: Theme.fg
                    border.width: volume.visualFocus ? 2 : 0
                }
            }
        }
    }
}
