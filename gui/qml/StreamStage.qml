import QtCore
import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import QtQuick.Controls
import AudioRoll

// Audio files have no notes by themselves, so their roll is listened for: what the audio sounds like at each pitch,
// falling toward the keyboard. When a paired MIDI exists, "From MIDI" draws its synchronized notes directly.
ColumnLayout {
    id: root
    required property Studio studio
    spacing: 12

    Settings {
        id: settings
        category: "StreamStage"
        property bool showWaveform: false
        property bool showPercussion: true
    }

    FileDialog {
        id: pairMidiDialog
        title: "Pair a MIDI file with this audio"
        nameFilters: ["MIDI files (*.mid *.midi)", "All files (*)"]
        onAccepted: root.studio.attachMidi(selectedFile)
    }

    component ModeButton: Rectangle {
        id: button
        property string label
        property bool on: false
        property int role: Accessible.RadioButton
        signal clicked
        implicitWidth: text.implicitWidth + 24
        implicitHeight: 26
        radius: 13
        activeFocusOnTab: true
        color: on ? Qt.rgba(Theme.violet.r, Theme.violet.g, Theme.violet.b, 0.28) : "transparent"
        border.color: activeFocus ? Theme.cyan : on ? Theme.violet : Theme.stroke
        Accessible.role: button.role
        Accessible.name: label
        Accessible.checked: on
        Accessible.onPressAction: clicked()
        Accessible.onToggleAction: clicked()
        Keys.onSpacePressed: clicked()
        Keys.onReturnPressed: clicked()
        Text {
            id: text
            anchors.centerIn: parent
            text: button.label
            color: button.on ? Theme.text : Theme.textDim
            font.pixelSize: 12
            font.weight: Font.DemiBold
        }
        TapHandler { onTapped: button.clicked() }
    }

    Flow {
        Layout.fillWidth: true
        spacing: 8
        PillComboBox {
            id: analysisMode
            implicitWidth: 156
            implicitHeight: 30
            font.pixelSize: 12
            model: root.studio.hasMidi
                ? [qsTr("Fast analysis"), qsTr("Detailed notes"), qsTr("Acoustic events"), qsTr("From MIDI")]
                : [qsTr("Fast analysis"), qsTr("Detailed notes"), qsTr("Acoustic events")]
            currentIndex: root.studio.rollSource
            Accessible.name: qsTr("Audio note analysis")
            ToolTip.visible: hovered
            ToolTip.text: root.studio.hasMidi
                ? qsTr("From MIDI draws the notes in the paired MIDI file. Pick an analysis to listen for them instead; the choice is remembered.")
                : qsTr("Detailed notes reduces overtones and noise. Acoustic events rebuilds each note and drum hit over time. Playback stays available while either listens.")
            onActivated: index => {
                root.studio.rollSource = index
                currentIndex = Qt.binding(() => root.studio.rollSource)
            }
        }
        ModeButton {
            visible: !root.studio.usingMidi
            label: qsTr("Percussion")
            role: Accessible.CheckBox
            on: settings.showPercussion
            onClicked: settings.showPercussion = !settings.showPercussion
            ToolTip.visible: percussionHover.hovered
            ToolTip.text: qsTr("Blend percussion into the roll. Different impacts use different keys based on their frequency content.")
            HoverHandler { id: percussionHover }
        }
        ModeButton {
            visible: !root.studio.usingMidi && root.studio.analysisMode === 1
            label: qsTr("New tracker")
            role: Accessible.CheckBox
            on: root.studio.newTracker
            onClicked: root.studio.newTracker = !root.studio.newTracker
            ToolTip.visible: trackerHover.hovered
            ToolTip.text: qsTr("Prototype: decide which detailed notes to draw with a probabilistic tracker instead of the rules. Switches in place, without listening again.")
            HoverHandler { id: trackerHover }
        }
        ModeButton {
            label: root.studio.hasMidi ? qsTr("MIDI: %1").arg(root.studio.midiName) : qsTr("Pair MIDI…")
            role: Accessible.Button
            on: root.studio.usingMidi
            onClicked: pairMidiDialog.open()
            ToolTip.visible: pairHover.hovered
            ToolTip.text: qsTr("Pair an external .mid or .midi file with this audio track for synchronized piano roll display and video export.")
            HoverHandler { id: pairHover }
        }
        RowLayout {
            visible: root.studio.channelPairs.length > 1
            Text {
                text: qsTr("Listen to channels")
                color: Theme.text
            }
            PillComboBox {
                model: root.studio.channelPairs
                currentIndex: root.studio.channelPair
                enabled: !root.studio.busy
                Accessible.name: qsTr("Playback channels")
                onActivated: index => {
                    root.studio.selectChannelPair(index)
                    currentIndex = Qt.binding(() => root.studio.channelPair)
                }
            }
        }
    }

    RowLayout {
        visible: !root.studio.usingMidi
        Layout.fillWidth: true
        spacing: 8
        Text {
            Layout.fillWidth: true
            text: Math.round(roll.fallSeconds * 1000) + " ms ahead · scroll to zoom · drag to scrub"
            color: Theme.textFaint
            font.pixelSize: 11
            elide: Text.ElideRight
        }
        ModeButton {
            label: qsTr("Waveform")
            role: Accessible.CheckBox
            on: settings.showWaveform
            onClicked: settings.showWaveform = !settings.showWaveform
        }
        Item { implicitWidth: 8 }
        Text {
            text: qsTr("Colour by")
            color: Theme.textFaint
            font.pixelSize: 12
        }
        ModeButton {
            label: qsTr("Pitch")
            on: roll.colorMode === SpectrumRoll.ByPitch
            onClicked: roll.colorMode = SpectrumRoll.ByPitch
        }
        ModeButton {
            label: qsTr("Stereo")
            on: roll.colorMode === SpectrumRoll.ByStereo
            onClicked: roll.colorMode = SpectrumRoll.ByStereo
        }
    }

    Item {
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.minimumHeight: 160

        PianoRollView {
            anchors.fill: parent
            visible: root.studio.usingMidi
            studio: root.studio
        }
        RollFrame {
            anchors.fill: parent
            visible: !root.studio.usingMidi
            SpectrumRoll {
                id: roll
                anchors.fill: parent
                studio: root.studio
                showPercussion: settings.showPercussion
            }
            KeyLabels { roll: roll }
        }
        Text {
            anchors.centerIn: parent
            anchors.verticalCenterOffset: -roll.keyboardTop / 2 + roll.height / 4
            visible: root.studio.analysing && !root.studio.usingMidi
            text: root.studio.analysisMode > 0 ? qsTr("Finding notes…") : qsTr("Listening to the audio…")
            color: Theme.textDim
            font.pixelSize: 14
        }
    }
    Waveform {
        visible: settings.showWaveform
        Layout.fillWidth: true
        Layout.preferredHeight: 52
        peaks: root.studio.peaks
        duration: root.studio.duration
        position: root.studio.position
        hasLoop: root.studio.hasLoop
        loopStart: root.studio.loopStart
        loopEnd: root.studio.loopEnd
        tintA: Theme.cyan
        tintB: Theme.violet
        property bool resumeAfterScrub: false
        onScrubStarted: {
            resumeAfterScrub = root.studio.playing
            if (resumeAfterScrub) root.studio.pause()
        }
        onScrubEnded: {
            if (resumeAfterScrub) root.studio.play()
            resumeAfterScrub = false
        }
        onSeekRequested: seconds => root.studio.seek(seconds)
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 12
        Repeater {
            model: [
                { label: "Sample rate", value: Theme.hz(root.studio.rate) },
                { label: "Channels", value: root.studio.sourceChannels },
                { label: "Length", value: Theme.clock(root.studio.duration) },
                { label: "Loop", value: root.studio.hasLoop
                    ? Theme.clock(root.studio.loopStart) + " → " + Theme.clock(root.studio.loopEnd) : "None" }
            ]
            delegate: Rectangle {
                required property var modelData
                Layout.fillWidth: true
                implicitHeight: 64
                radius: Theme.radius
                color: Theme.panel
                border.color: Theme.stroke
                Column {
                    anchors.centerIn: parent
                    spacing: 4
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: Math.min(implicitWidth, parent.parent.width - 20)
                        horizontalAlignment: Text.AlignHCenter
                        fontSizeMode: Text.HorizontalFit
                        minimumPixelSize: 11
                        text: parent.parent.modelData.value
                        color: Theme.text
                        font.pixelSize: 17
                        font.weight: Font.Bold
                    }
                    Text {
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: parent.parent.modelData.label
                        color: Theme.textFaint
                        font.pixelSize: 11
                    }
                }
            }
        }
    }
}
