import QtQuick
import QtQuick.Controls.Basic as C
import QtQuick.Layouts
import AudioRoll

Rectangle {
    id: root
    required property Studio studio
    implicitHeight: 76
    radius: Theme.radius
    color: Theme.panel
    border.color: Theme.stroke
    opacity: studio.canPlay ? 1 : 0.55

    readonly property bool compact: width < 600

    GridLayout {
        id: controls
        anchors.fill: parent
        anchors.leftMargin: 18
        anchors.rightMargin: 18
        columns: 2
        columnSpacing: root.compact ? 8 : 12
        rowSpacing: 0

        RowLayout {
            id: playback
            Layout.fillWidth: true
            spacing: root.compact ? 8 : 12

            Rectangle {
                implicitWidth: 38
                implicitHeight: 38
                Layout.minimumWidth: implicitWidth
                radius: 19
                color: stopMouse.containsMouse ? Theme.panelHi : Theme.bgDeep
                border.color: activeFocus ? Theme.cyan : Theme.stroke
                activeFocusOnTab: true
                Accessible.role: Accessible.Button
                Accessible.name: "Stop"
                Accessible.onPressAction: if (root.studio.canPlay) root.studio.stop()
                Keys.onSpacePressed: if (root.studio.canPlay) root.studio.stop()
                Keys.onReturnPressed: if (root.studio.canPlay) root.studio.stop()
                Rectangle { anchors.centerIn: parent; width: 12; height: 12; radius: 2; color: Theme.text }
                MouseArea {
                    id: stopMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: root.studio.canPlay
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.studio.stop()
                }
            }

            Item {
                id: playButton
                implicitWidth: 52
                implicitHeight: 52
                Layout.minimumWidth: implicitWidth
                activeFocusOnTab: true
                Accessible.role: Accessible.Button
                Accessible.name: root.studio.playing ? "Pause" : "Play"
                Accessible.onPressAction: if (root.studio.canPlay) root.studio.togglePlay()
                Keys.onSpacePressed: if (root.studio.canPlay) root.studio.togglePlay()
                Keys.onReturnPressed: if (root.studio.canPlay) root.studio.togglePlay()
                Rectangle {
                    anchors.centerIn: parent
                    width: 60
                    height: 60
                    radius: 30
                    color: Theme.accent
                    opacity: root.studio.playing ? 0.16 : 0.0
                    Behavior on opacity { NumberAnimation { duration: 200 } }
                }
                Rectangle {
                    anchors.fill: parent
                    radius: 26
                    border.color: Theme.cyan
                    border.width: playButton.activeFocus ? 2 : 0
                    gradient: Gradient {
                        GradientStop { position: 0; color: Theme.accent }
                        GradientStop { position: 1; color: Theme.violet }
                    }
                    Icon {
                        anchors.centerIn: parent
                        anchors.horizontalCenterOffset: root.studio.playing ? 0 : 1
                        name: root.studio.playing ? "pause" : "play"
                        color: "white"
                        size: 22
                    }
                }
                MouseArea {
                    anchors.fill: parent
                    enabled: root.studio.canPlay
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.studio.togglePlay()
                }
            }

            Column {
                Layout.preferredWidth: 100
                spacing: 2
                Text {
                    text: Theme.clock(root.studio.position)
                    color: Theme.text
                    font.pixelSize: 22
                    font.weight: Font.Bold
                    font.family: "Menlo"
                }
                Text {
                    text: "of " + Theme.clock(root.studio.duration)
                    color: Theme.textFaint
                    font.pixelSize: 11
                    font.family: "Menlo"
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
                    color: Theme.bgDeep
                    Rectangle {
                        width: seek.visualPosition * parent.width
                        height: parent.height
                        radius: 3
                        gradient: Gradient {
                            orientation: Gradient.Horizontal
                            GradientStop { position: 0; color: Theme.accent }
                            GradientStop { position: 1; color: Theme.violet }
                        }
                    }
                }
                handle: Rectangle {
                    x: seek.leftPadding + seek.visualPosition * (seek.availableWidth - width)
                    y: seek.topPadding + seek.availableHeight / 2 - height / 2
                    width: 16
                    height: 16
                    radius: 8
                    color: "white"
                    visible: seek.enabled
                }
            }
        }

        RowLayout {
            id: options
            Layout.alignment: Qt.AlignRight
            spacing: root.compact ? 8 : 12

            Rectangle {
                implicitWidth: repeatContent.implicitWidth + 32
                implicitHeight: 32
                Layout.minimumWidth: implicitWidth
                Layout.preferredWidth: implicitWidth
                radius: 16
                color: root.studio.repeat ? Qt.rgba(1, 0.82, 0.4, 0.16) : Theme.bgDeep
                border.color: activeFocus ? Theme.cyan : root.studio.repeat ? Theme.gold : Theme.stroke
                activeFocusOnTab: true
                Accessible.role: Accessible.CheckBox
                Accessible.name: "Loop"
                Accessible.checkable: true
                Accessible.checked: root.studio.repeat
                Accessible.onToggleAction: root.studio.repeat = !root.studio.repeat
                Accessible.onPressAction: root.studio.repeat = !root.studio.repeat
                Keys.onSpacePressed: root.studio.repeat = !root.studio.repeat
                Keys.onReturnPressed: root.studio.repeat = !root.studio.repeat
                Row {
                    id: repeatContent
                    anchors.centerIn: parent
                    spacing: 7
                    Icon {
                        name: "loop"
                        color: repeatLabel.color
                        size: 15
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Text {
                        id: repeatLabel
                        visible: !root.compact
                        text: "Loop"
                        color: root.studio.repeat ? Theme.gold : Theme.textDim
                        font.pixelSize: 12
                        font.weight: Font.DemiBold
                        anchors.verticalCenter: parent.verticalCenter
                    }
                }
                TapHandler { onTapped: root.studio.repeat = !root.studio.repeat }
            }

            Rectangle {
                id: autoVolumeButton
                readonly property string signedGain: (root.studio.autoGainDb < 0 ? "−" : "+")
                                                     + Math.abs(root.studio.autoGainDb).toFixed(1) + " dB"
                visible: Math.abs(root.studio.autoGainDb) >= 0.05
                implicitWidth: autoLabel.implicitWidth + 32
                implicitHeight: 32
                Layout.minimumWidth: implicitWidth
                Layout.preferredWidth: implicitWidth
                radius: 16
                color: root.studio.autoVolume ? Qt.rgba(0.49, 0.36, 1, 0.22) : Theme.bgDeep
                border.color: activeFocus ? Theme.cyan : root.studio.autoVolume ? Theme.violet : Theme.stroke
                activeFocusOnTab: true
                Accessible.role: Accessible.CheckBox
                Accessible.name: "Auto volume"
                Accessible.description: autoTip.text
                Accessible.checkable: true
                Accessible.checked: root.studio.autoVolume
                Accessible.onToggleAction: root.studio.autoVolume = !root.studio.autoVolume
                Accessible.onPressAction: root.studio.autoVolume = !root.studio.autoVolume
                Keys.onSpacePressed: root.studio.autoVolume = !root.studio.autoVolume
                Keys.onReturnPressed: root.studio.autoVolume = !root.studio.autoVolume
                Text {
                    id: autoLabel
                    anchors.centerIn: parent
                    text: root.compact ? autoVolumeButton.signedGain : "Auto volume " + autoVolumeButton.signedGain
                    color: root.studio.autoVolume ? Theme.text : Theme.textDim
                    font.pixelSize: 12
                    font.weight: Font.DemiBold
                }
                HoverHandler { id: autoHover }
                C.ToolTip {
                    id: autoTip
                    visible: autoHover.hovered
                    text: "Auto volume adjusts playback by " + autoVolumeButton.signedGain + ". Exports keep their original levels."
                }
                TapHandler { onTapped: root.studio.autoVolume = !root.studio.autoVolume }
            }

            Row {
                Layout.minimumWidth: implicitWidth
                Layout.preferredWidth: implicitWidth
                spacing: 8
                Icon {
                    visible: !root.compact
                    name: root.studio.volume > 0 ? "volume" : "mute"
                    color: Theme.textDim
                    size: 18
                    anchors.verticalCenter: parent.verticalCenter
                }
                C.Slider {
                    id: volume
                    width: root.compact ? 56 : 96
                    anchors.verticalCenter: parent.verticalCenter
                    from: 0
                    to: 1
                    value: root.studio.volume
                    onMoved: root.studio.volume = value
                    background: Rectangle {
                        x: volume.leftPadding
                        y: volume.topPadding + volume.availableHeight / 2 - height / 2
                        width: volume.availableWidth
                        height: 4
                        radius: 2
                        color: Theme.bgDeep
                        Rectangle { width: volume.visualPosition * parent.width; height: parent.height; radius: 2; color: Theme.cyan }
                    }
                    handle: Rectangle {
                        x: volume.leftPadding + volume.visualPosition * (volume.availableWidth - width)
                        y: volume.topPadding + volume.availableHeight / 2 - height / 2
                        width: 12
                        height: 12
                        radius: 6
                        color: Theme.text
                    }
                }
            }
        }
    }
}
