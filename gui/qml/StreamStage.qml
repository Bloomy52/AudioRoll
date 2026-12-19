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
    spacing: 10

    function clock(seconds) {
        const whole = Math.floor(seconds)
        return Math.floor(whole / 60) + ":" + String(whole % 60).padStart(2, "0")
    }

    Settings {
        id: settings
        category: "StreamStage"
        property bool showWaveform: false
        property bool showPercussion: true
        property bool showContours: true
    }

    FileDialog {
        id: pairMidiDialog
        title: "Pair a MIDI file with this audio"
        nameFilters: ["MIDI files (*.mid *.midi)", "All files (*)"]
        onAccepted: root.studio.attachMidi(selectedFile)
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 8
        Flow {
            Layout.fillWidth: true
            spacing: 8
            PillComboBox {
                id: analysisMode
                implicitWidth: 156
                model: {
                    const modes = [qsTr("Fast analysis"), qsTr("Detailed notes"), qsTr("Acoustic events")]
                    if (root.studio.basicPitchAvailable) modes.push(qsTr("Basic Pitch"))
                    if (root.studio.hasMidi) modes.push(qsTr("From MIDI"))
                    return modes
                }
                // From MIDI is source 4; without Basic Pitch it sits one slot earlier in the list.
                readonly property int midiSlot: root.studio.basicPitchAvailable ? 4 : 3
                function slotOf(source) { return source === 4 ? midiSlot : source }
                currentIndex: slotOf(root.studio.rollSource)
                Accessible.name: qsTr("Audio note analysis")
                ToolTip.visible: hovered
                ToolTip.text: root.studio.hasMidi
                    ? qsTr("From MIDI draws the notes in the paired MIDI file. Pick an analysis to listen for them instead; the choice is remembered.")
                    : qsTr("Detailed notes reduces overtones and noise. Acoustic events rebuilds each note and drum hit over time. Basic Pitch uses CoreML to detect polyphonic notes and voices. Playback stays available while analysing.")
                onActivated: index => {
                    root.studio.rollSource = index === midiSlot ? 4 : index
                    currentIndex = Qt.binding(() => slotOf(root.studio.rollSource))
                }
            }
            ToggleButton {
                visible: !root.studio.usingMidi && root.studio.analysisMode !== 3
                text: qsTr("Percussion")
                on: settings.showPercussion
                onClicked: settings.showPercussion = !settings.showPercussion
                tip: qsTr("Blend percussion into the roll. Different impacts use different keys based on their frequency content.")
            }
            ToggleButton {
                visible: !root.studio.usingMidi && root.studio.analysisMode === 3
                text: qsTr("Contours")
                on: settings.showContours
                onClicked: settings.showContours = !settings.showContours
                tip: qsTr("Overlay continuous pitch ribbons for vibrato, slides, and pitch bends detected by Basic Pitch.")
            }
            ToggleButton {
                visible: !root.studio.usingMidi && root.studio.analysisMode === 3
                text: qsTr("Vocal")
                on: root.studio.vocalMode
                onClicked: root.studio.vocalMode = !root.studio.vocalMode
                tip: qsTr("Follow a single sung melody line: vibrato and consonant dips stay one note and harmonic ghosts are dropped. Turn off for chords and full mixes.")
            }
            ToggleButton {
                visible: !root.studio.usingMidi && root.studio.analysisMode === 3 && root.studio.stemSeparationAvailable
                text: qsTr("Separate vocals")
                on: root.studio.separateVocals
                onClicked: root.studio.separateVocals = !root.studio.separateVocals
                tip: qsTr("Pull the voices out of the mix with a stem separator before finding notes, so the band stops being heard as notes. It takes a little longer, once per track. Works with or without Vocal.")
            }
            PillComboBox {
                visible: !root.studio.usingMidi && root.studio.analysisMode === 3 && root.studio.vocalMode
                implicitWidth: 150
                model: [qsTr("Typical voice"), qsTr("Low voice"), qsTr("High voice")]
                // Stored as 0 low, 1 typical, 2 high; listed typical first.
                readonly property var voiceOf: [1, 0, 2]
                currentIndex: voiceOf.indexOf(root.studio.vocalVoice)
                Accessible.name: qsTr("Singer's voice")
                ToolTip.visible: hovered
                ToolTip.text: qsTr("Which notes count as the singer and which as accompaniment. Pick Low for bass and baritone leads, High for sopranos, to stop the line dropping onto the band.")
                onActivated: index => root.studio.vocalVoice = voiceOf[index]
            }
            PillButton {
                readonly property bool trimmed: root.studio.vocalStart >= 0
                visible: !root.studio.usingMidi && root.studio.analysisMode === 3 && root.studio.vocalMode
                text: trimmed ? qsTr("Sung from %1").arg(root.clock(root.studio.vocalStart)) : qsTr("Sung from here")
                tip: qsTr("Mark the playhead as where the singing starts. Nothing before it is drawn, which silences an instrumental intro.")
                onClicked: root.studio.setVocalStart(trimmed ? -1 : root.studio.position)
            }
            PillButton {
                readonly property bool trimmed: root.studio.vocalEnd >= 0
                visible: !root.studio.usingMidi && root.studio.analysisMode === 3 && root.studio.vocalMode
                text: trimmed ? qsTr("Sung until %1").arg(root.clock(root.studio.vocalEnd)) : qsTr("Sung until here")
                tip: qsTr("Mark the playhead as where the singing ends. Nothing after it is drawn. Click again to clear.")
                onClicked: root.studio.setVocalEnd(trimmed ? -1 : root.studio.position)
            }
            ToggleButton {
                visible: !root.studio.usingMidi && root.studio.analysisMode === 1
                text: qsTr("New tracker")
                on: root.studio.newTracker
                onClicked: root.studio.newTracker = !root.studio.newTracker
                tip: qsTr("Prototype: decide which detailed notes to draw with a probabilistic tracker instead of the rules. Switches in place, without listening again.")
            }
            ToggleButton {
                text: root.studio.hasMidi ? qsTr("MIDI: %1").arg(root.studio.midiName) : qsTr("Pair MIDI…")
                role: Accessible.Button
                on: root.studio.usingMidi
                onClicked: pairMidiDialog.open()
                tip: qsTr("Pair an external .mid or .midi file with this audio track for synchronized piano roll display and video export.")
            }
            Row {
                visible: root.studio.audioTracks.length > 1
                spacing: 6
                UiText {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Audio track")
                }
                PillComboBox {
                    model: root.studio.audioTracks
                    currentIndex: root.studio.audioTrack
                    enabled: !root.studio.busy
                    Accessible.name: qsTr("Audio track")
                    onActivated: index => {
                        root.studio.selectAudioTrack(index)
                        currentIndex = Qt.binding(() => root.studio.audioTrack)
                    }
                }
            }
            Row {
                visible: root.studio.channelPairs.length > 1
                spacing: 6
                UiText {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Listen to channels")
                }
                PillComboBox {
                    model: root.studio.channelPairs
                    currentIndex: root.studio.channelPair
                    enabled: !root.studio.busy && !(root.studio.spatialSupported && root.studio.spatialEnabled)
                    Accessible.name: qsTr("Playback channels")
                    ToolTip.visible: hovered && root.studio.spatialSupported && root.studio.spatialEnabled
                    ToolTip.text: qsTr("Spatial audio renders all %1 channels at once.").arg(root.studio.sourceChannels)
                    onActivated: index => {
                        root.studio.selectChannelPair(index)
                        currentIndex = Qt.binding(() => root.studio.channelPair)
                    }
                }
            }
        }
        ToggleButton {
            visible: !root.studio.usingMidi
            Layout.alignment: Qt.AlignTop
            text: qsTr("Waveform")
            on: settings.showWaveform
            onClicked: settings.showWaveform = !settings.showWaveform
        }
        PillComboBox {
            visible: !root.studio.usingMidi
            Layout.alignment: Qt.AlignTop
            implicitWidth: 164
            model: [qsTr("Colour by pitch"), qsTr("Colour by stereo")]
            currentIndex: roll.colorMode === SpectrumRoll.ByStereo ? 1 : 0
            Accessible.name: qsTr("Colour by")
            onActivated: index => roll.colorMode = index === 1 ? SpectrumRoll.ByStereo : SpectrumRoll.ByPitch
        }
    }

    UiText {
        visible: !root.studio.usingMidi
        Layout.fillWidth: true
        text: Math.round(roll.fallSeconds * 1000) + " ms ahead · scroll to zoom · drag to scrub"
        color: Theme.fgDim
        font.pixelSize: 12
        elide: Text.ElideRight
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
                showContours: settings.showContours
            }
            KeyLabels { roll: roll }
        }
        Text {
            anchors.centerIn: parent
            anchors.verticalCenterOffset: -roll.keyboardTop / 2 + roll.height / 4
            visible: root.studio.analysing && !root.studio.usingMidi
            text: root.studio.separationProgress >= 0
                ? qsTr("Separating vocals… %1%").arg(Math.round(root.studio.separationProgress * 100))
                : root.studio.analysisMode > 0 ? qsTr("Finding notes…") : qsTr("Listening to the audio…")
            color: Theme.textDim
            font.pixelSize: 14
        }
    }
    Waveform {
        visible: settings.showWaveform
        Layout.fillWidth: true
        Layout.preferredHeight: 46
        peaks: root.studio.peaks
        duration: root.studio.duration
        position: root.studio.position
        hasLoop: root.studio.hasLoop
        loopStart: root.studio.loopStart
        loopEnd: root.studio.loopEnd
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
}
