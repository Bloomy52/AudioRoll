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
    visible: true
    title: core.loaded ? (core.currentName.length ? core.currentName + " — AudioRoll" : core.libraryName + " — AudioRoll") : "AudioRoll"
    color: Theme.bg

    Studio {
        id: core
        objectName: "studio"
    }

    // Soft colour glows behind the panels.
    Rectangle {
        x: -200; y: -240; width: 700; height: 700; radius: 350
        color: Qt.rgba(0.49, 0.36, 1, 0.14)
    }
    Rectangle {
        x: parent.width - 420; y: parent.height - 360; width: 640; height: 640; radius: 320
        color: Qt.rgba(1, 0.31, 0.64, 0.10)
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
        title: "Open audio or MIDI"
        nameFilters: [
            "Audio & MIDI (*.wav *.mp3 *.flac *.ogg *.opus *.m4a *.aac *.aiff *.aif *.wma *.wv *.mka *.mid *.midi)",
            "Audio files (*.wav *.mp3 *.flac *.ogg *.opus *.m4a *.aac *.aiff *.aif *.wma *.wv *.mka *.mp4 *.mov *.mkv *.webm)",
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

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.gutter
        spacing: 12

        // Header
        RowLayout {
            Layout.fillWidth: true
            spacing: 14

            Rectangle {
                width: 42
                height: 42
                radius: 13
                gradient: Gradient {
                    GradientStop { position: 0; color: Theme.accent }
                    GradientStop { position: 1; color: Theme.violet }
                }
                Icon { anchors.centerIn: parent; name: "note"; color: "white"; size: 28 }
            }
            Column {
                spacing: 1
                Text {
                    text: "PIANO & SPECTRUM"
                    color: Theme.textDim
                    font.pixelSize: 11
                    font.letterSpacing: 3
                    font.weight: Font.DemiBold
                }
                Text {
                    text: "AudioRoll"
                    color: Theme.text
                    font.pixelSize: 21
                    font.weight: Font.Bold
                }
            }
            Item { Layout.fillWidth: true }
            Chip {
                visible: core.loaded
                text: core.libraryName
                tint: Theme.cyan
            }
            Chip {
                visible: core.libraryInfo.length > 0
                text: core.libraryInfo
                tint: Theme.violet
            }
            PillButton {
                glyph: "folder"
                text: "Open folder"
                tip: "Scan a folder for audio and MIDI files."
                onClicked: folderDialog.open()
            }
            PillButton {
                glyph: "eject"
                text: "Open file"
                primary: true
                onClicked: fileDialog.open()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14

            Sidebar {
                Layout.preferredWidth: 280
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
                spacing: 12

                // Now playing header
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Text {
                        Layout.fillWidth: true
                        text: core.currentName.length ? core.currentName : (core.loaded ? "Choose a file" : "Welcome")
                        elide: Text.ElideRight
                        color: Theme.text
                        font.pixelSize: 28
                        font.weight: Font.Bold
                    }
                    Flow {
                        Layout.fillWidth: true
                        spacing: 8
                        Chip {
                            visible: core.currentKind.length > 0
                            text: core.currentKind === "midi" ? "MIDI" : "Audio"
                            tint: core.currentKind === "midi" ? Theme.accent : Theme.cyan
                        }
                        Chip { visible: core.ready; text: Theme.hz(core.rate); tint: Theme.violet }
                        Chip { visible: core.ready; text: Theme.clock(core.duration); tint: Theme.violet }
                        Chip {
                            visible: core.currentKind === "midi" || core.usingMidi
                            text: core.noteCount + " notes"
                            tint: Theme.violet
                        }
                        Chip {
                            visible: (core.currentKind === "midi" || core.usingMidi) && core.tempos.length > 0
                            text: core.tempos.length > 0 ? core.tempos[0].bpm + " BPM" : ""
                            tint: Theme.violet
                        }
                        Chip { visible: core.hasLoop; text: "Loops"; tint: Theme.gold }
                        Chip { visible: core.currentSet.length > 0; text: core.currentSet; tint: Theme.textDim }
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
                        radius: Theme.radius
                        color: Theme.panel
                        border.color: Theme.stroke
                        Column {
                            anchors.centerIn: parent
                            spacing: 10
                            width: Math.min(parent.width - 60, 440)
                            Icon {
                                anchors.horizontalCenter: parent.horizontalCenter
                                name: core.statusIsError && core.currentName.length ? "warning" : "notes"
                                color: core.statusIsError && core.currentName.length ? Theme.bad : Theme.violet
                                size: 56
                            }
                            Text {
                                width: parent.width
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.WordWrap
                                text: core.statusIsError && core.currentName.length
                                    ? core.status
                                    : (core.loaded
                                       ? "Pick an audio or MIDI file from the library."
                                       : "Drop an audio file, MIDI file, or folder here, or press "
                                         + (Qt.platform.os === "osx" ? "⌘O." : "Ctrl+O."))
                                color: Theme.textDim
                                font.pixelSize: 14
                            }
                        }
                    }

                    // Busy veil
                    Rectangle {
                        anchors.fill: parent
                        visible: core.busy
                        radius: Theme.radius
                        color: "#cc0a0818"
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
                                border.color: Theme.stroke
                                Rectangle {
                                    width: 12; height: 12; radius: 6
                                    color: Theme.accent
                                    x: 16; y: -4
                                }
                                RotationAnimator on rotation {
                                    from: 0; to: 360; duration: 900
                                    loops: Animation.Infinite
                                    running: core.busy
                                }
                            }
                            Text {
                                anchors.horizontalCenter: parent.horizontalCenter
                                text: core.busyText
                                color: Theme.text
                                font.pixelSize: 14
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
                }
            }

            ExportPanel {
                Layout.preferredWidth: 300
                Layout.fillWidth: false
                Layout.fillHeight: true
                visible: core.loaded
                studio: core
            }
        }

        // Status bar
        RowLayout {
            Layout.fillWidth: true
            spacing: 10
            Rectangle {
                width: 8
                height: 8
                radius: 4
                color: core.statusIsError ? Theme.bad : Theme.good
                visible: core.status.length > 0
            }
            Text {
                Layout.fillWidth: true
                text: core.status
                elide: Text.ElideRight
                color: core.statusIsError ? Theme.bad : Theme.textDim
                font.pixelSize: 12
            }
            Text {
                visible: core.notices.length > 0
                text: core.notices.length + (core.notices.length === 1 ? " notice" : " notices")
                color: Theme.gold
                font.pixelSize: 12
                C.ToolTip.visible: noticeHover.hovered
                C.ToolTip.text: core.notices.join("\n")
                HoverHandler { id: noticeHover }
            }
        }
    }
}
