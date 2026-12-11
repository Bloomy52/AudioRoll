import QtQuick
import QtQuick.Controls.Basic as C
import QtQuick.Dialogs
import QtQuick.Layouts
import AudioRoll

C.ApplicationWindow {
    id: window
    width: 1380
    height: 860
    minimumWidth: 1080
    minimumHeight: 660
    property bool spatialPanelOpen: false
    visible: true
    title: core.loaded ? (core.currentName.length ? core.currentName + " — AudioRoll" : core.libraryName + " — AudioRoll") : "AudioRoll"
    color: Theme.ink
    palette.toolTipBase: Theme.surface
    palette.toolTipText: Theme.fg
    palette.dark: Theme.divider

    Studio {
        id: core
        objectName: "studio"
    }

    // A text field keeps keyboard focus after a click elsewhere, and while it has focus it
    // swallows Space before the shortcut below sees it. Hand focus back on any outside tap.
    TapHandler {
        onTapped: eventPoint => {
            const f = window.activeFocusItem
            if (!f || !(f instanceof TextInput))
                return
            const field = f.parent
            const q = field.mapFromItem(null, eventPoint.scenePosition)
            if (q.x < 0 || q.y < 0 || q.x > field.width || q.y > field.height)
                window.contentItem.forceActiveFocus()
        }
    }

    Shortcut {
        sequence: "Space"
        enabled: core.canPlay
        onActivated: core.togglePlay()
    }
    Shortcut {
        sequences: [StandardKey.Open]
        onActivated: fileDialog.open()
    }
    Shortcut {
        sequence: "Ctrl+Shift+O"
        onActivated: folderDialog.open()
    }

    FileDialog {
        id: fileDialog
        title: "Open audio, video, or MIDI"
        nameFilters: [
            "Audio, Video & MIDI (*.wav *.mp3 *.flac *.ogg *.opus *.m4a *.aac *.aiff *.aif *.wma *.wv *.mka *.mp4 *.m4v *.mov *.mkv *.webm *.avi *.ts *.mts *.m2ts *.mpg *.mpeg *.wmv *.flv *.ogv *.3gp *.mid *.midi)",
            "Audio files (*.wav *.mp3 *.flac *.ogg *.opus *.m4a *.aac *.aiff *.aif *.wma *.wv *.mka *.caf *.ac3 *.dts)",
            "Video files (*.mp4 *.m4v *.mov *.mkv *.webm *.avi *.ts *.mts *.m2ts *.mpg *.mpeg *.wmv *.flv *.ogv *.3gp *.3g2)",
            "MIDI files (*.mid *.midi)",
            "All files (*)"
        ]
        onAccepted: core.openPath(selectedFile)
    }
    FolderDialog {
        id: folderDialog
        title: "Open a folder of audio or MIDI files"
        onAccepted: core.openPath(selectedFolder)
    }

    DropArea {
        anchors.fill: parent
        onDropped: drop => { if (drop.hasUrls) core.openPath(drop.urls[0]) }
    }

    // The facts about the open sound, as one line under its name.
    function describe() {
        const facts = []
        if (core.currentKind.length) facts.push(core.currentKind === "midi" ? "MIDI" : "Audio")
        if (core.currentSet.length) facts.push(core.currentSet)
        if (core.ready) {
            facts.push(Theme.hz(core.rate))
            if (core.currentKind === "audio")
                facts.push(core.sourceChannels + (core.sourceChannels === 1 ? " channel" : " channels"))
            facts.push(Theme.clock(core.duration))
        }
        if (core.currentKind === "midi" || core.usingMidi) {
            facts.push(core.noteCount + " notes")
            if (core.tempos.length > 0) facts.push(core.tempos[0].bpm + " BPM")
        }
        if (core.hasLoop) facts.push("loops " + Theme.clock(core.loopStart) + " to " + Theme.clock(core.loopEnd))
        if (core.spatialSupported && core.spatialEnabled) facts.push("Spatial 3D")
        return facts.join(", ")
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Sidebar {
            Layout.preferredWidth: 286
            Layout.fillWidth: false
            Layout.fillHeight: true
            studio: core
            onOpenRequested: fileDialog.open()
            onOpenFolderRequested: folderDialog.open()
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredWidth: 0
            Layout.leftMargin: 16
            Layout.rightMargin: 16
            Layout.topMargin: 14
            Layout.bottomMargin: 14
            spacing: 10

            // Now playing header
            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2
                UiText {
                    Layout.fillWidth: true
                    text: core.currentName.length ? core.currentName : (core.loaded ? "Choose a file" : "Welcome")
                    elide: Text.ElideRight
                    font.family: Theme.displayFont
                    font.pixelSize: 34
                    font.weight: Font.Bold
                }
                UiText {
                    Layout.fillWidth: true
                    visible: text.length > 0
                    text: window.describe()
                    wrapMode: Text.WordWrap
                    color: Theme.fgDim
                }
            }

            // Stage
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                Loader {
                    anchors.fill: parent
                    active: core.ready && core.currentKind === "midi"
                    visible: active
                    sourceComponent: ColumnLayout {
                        spacing: 12
                        PianoRollView {
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            studio: core
                        }
                    }
                }
                Loader {
                    anchors.fill: parent
                    active: core.ready && core.currentKind === "audio"
                    visible: active
                    sourceComponent: StreamStage { studio: core }
                }

                // Empty and failed states
                Rectangle {
                    anchors.fill: parent
                    visible: !core.ready && !core.busy
                    radius: 16
                    color: Theme.ink
                    border.width: 2
                    border.color: core.statusIsError && core.currentName.length ? Theme.coral : Theme.divider
                    Column {
                        anchors.centerIn: parent
                        spacing: 12
                        width: Math.min(parent.width - 60, 440)
                        Icon {
                            anchors.horizontalCenter: parent.horizontalCenter
                            name: core.statusIsError && core.currentName.length ? "warning" : "notes"
                            color: core.statusIsError && core.currentName.length ? Theme.coral : Theme.marigold
                            size: 56
                        }
                        UiText {
                            width: parent.width
                            horizontalAlignment: Text.AlignHCenter
                            wrapMode: Text.WordWrap
                            text: core.statusIsError && core.currentName.length
                                ? core.status
                                : (core.loaded
                                   ? "Pick an audio or MIDI file from the library."
                                   : "Drop an audio, video, or MIDI file, or folder here, or press "
                                     + (Qt.platform.os === "osx" ? "⌘O." : "Ctrl+O."))
                            color: Theme.fgDim
                            font.pixelSize: 15
                        }
                    }
                }

                // Busy veil
                Rectangle {
                    anchors.fill: parent
                    visible: core.busy
                    radius: Theme.radius
                    color: Qt.rgba(Theme.ink.r, Theme.ink.g, Theme.ink.b, 0.85)
                    Column {
                        anchors.centerIn: parent
                        spacing: 14
                        Rectangle {
                            id: spinner
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 44
                            height: 44
                            radius: 22
                            color: "transparent"
                            border.width: 4
                            border.color: Theme.control
                            Rectangle {
                                width: 12; height: 12; radius: 6
                                color: Theme.marigold
                                x: 16; y: -4
                            }
                            RotationAnimator on rotation {
                                from: 0; to: 360; duration: 900
                                loops: Animation.Infinite
                                running: core.busy
                            }
                        }
                        UiText {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: core.busyText
                            font.pixelSize: 15
                        }
                        PillButton {
                            anchors.horizontalCenter: parent.horizontalCenter
                            visible: core.exportingVideo
                            text: "Cancel"
                            onClicked: core.cancelVideo()
                        }
                    }
                }
            }

            TransportBar {
                Layout.fillWidth: true
                studio: core
                spatialPanelOpen: window.spatialPanelOpen
                onSpatialPanelToggled: window.spatialPanelOpen = !window.spatialPanelOpen
            }
        }

        SpatialStagePanel {
            visible: core.spatialSupported && window.spatialPanelOpen
            Layout.preferredWidth: 296
            Layout.fillWidth: false
            Layout.fillHeight: true
            studio: core
            onCloseRequested: window.spatialPanelOpen = false
        }
    }
}
