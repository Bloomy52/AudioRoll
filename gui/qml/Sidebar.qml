import QtQuick
import QtQuick.Controls.Basic as C
import QtQuick.Layouts
import AudioRoll

// The one column beside the roll: opening files, then the library or the export options, then the status line.
Rectangle {
    id: root
    required property Studio studio
    signal openRequested
    signal openFolderRequested
    readonly property bool manyScenes: studio.scenes.length > 1
    readonly property bool mac: Qt.platform.os === "osx"
    // Nothing can be exported until something is open, so the library stays in front until then.
    property bool exportChosen: false
    readonly property bool showExport: exportChosen && studio.loaded

    color: Theme.surface

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 14
        spacing: 10

        UiText {
            text: "AudioRoll"
            font.family: Theme.displayFont
            font.pixelSize: 22
            font.weight: Font.Bold
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 6
            PillButton {
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                text: root.mac ? "Open file ⌘O" : "Open file"
                tip: root.mac ? "" : "Ctrl+O"
                onClicked: root.openRequested()
            }
            PillButton {
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                text: root.mac ? "Open folder ⇧⌘O" : "Open folder"
                tip: "Scan a folder for audio and MIDI files." + (root.mac ? "" : " Ctrl+Shift+O")
                onClicked: root.openFolderRequested()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 40
            radius: 12
            color: Theme.ink
            RowLayout {
                anchors.fill: parent
                anchors.margins: 4
                spacing: 4
                ToggleButton {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    text: "Library"
                    role: Accessible.PageTab
                    offColor: "transparent"
                    on: !root.showExport
                    onClicked: root.exportChosen = false
                }
                ToggleButton {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    text: "Export"
                    role: Accessible.PageTab
                    offColor: "transparent"
                    enabled: root.studio.loaded
                    on: root.showExport
                    onClicked: root.exportChosen = true
                }
            }
        }

        // Library
        ColumnLayout {
            visible: !root.showExport
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 9

            RowLayout {
                visible: root.studio.loaded
                Layout.fillWidth: true
                spacing: 8
                UiText {
                    Layout.fillWidth: true
                    text: root.studio.libraryName
                    elide: Text.ElideRight
                    font.weight: Font.DemiBold
                }
                UiText {
                    text: root.studio.sounds.count + (root.studio.sounds.count === 1 ? " item" : " items")
                    color: Theme.fgDim
                }
            }
            UiText {
                visible: root.studio.libraryInfo.length > 0
                Layout.fillWidth: true
                text: root.studio.libraryInfo
                elide: Text.ElideRight
                color: Theme.fgDim
                font.pixelSize: 12
            }

            C.TextField {
                id: search
                Layout.fillWidth: true
                visible: root.studio.loaded
                placeholderText: "Search by name or format"
                placeholderTextColor: Theme.fgDim
                color: Theme.fg
                selectionColor: Theme.controlHi
                selectedTextColor: Theme.fg
                font.family: Theme.bodyFont
                font.pixelSize: 13
                leftPadding: 10
                selectByMouse: true
                onTextChanged: root.studio.sounds.text = text
                Keys.onEscapePressed: focus = false
                onAccepted: focus = false
                Connections {
                    target: root.studio
                    function onLibraryChanged() { search.text = "" }
                }
                background: Rectangle {
                    implicitHeight: 32
                    radius: 8
                    color: Theme.ink
                    border.color: search.activeFocus ? Theme.marigold : "transparent"
                }
            }

            PillComboBox {
                id: scenePicker
                visible: root.manyScenes
                Layout.fillWidth: true
                Accessible.name: qsTr("Folder")
                model: ["All folders"].concat(root.studio.scenes)
                currentIndex: root.studio.sounds.scene + 1
                onActivated: index => root.studio.sounds.scene = index - 1
                Connections {
                    target: root.studio
                    function onLibraryChanged() { scenePicker.currentIndex = 0 }
                }
            }

            RowLayout {
                visible: root.studio.loaded
                Layout.fillWidth: true
                spacing: 4
                Repeater {
                    model: [
                        { label: "All", kind: "", count: root.studio.audioCount + root.studio.midiCount },
                        { label: "Audio", kind: "audio", count: root.studio.audioCount },
                        { label: "MIDI", kind: "midi", count: root.studio.midiCount }
                    ]
                    delegate: ToggleButton {
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.preferredWidth: 1
                        text: modelData.label + " " + modelData.count
                        role: Accessible.RadioButton
                        on: root.studio.sounds.kind === modelData.kind
                        onClicked: root.studio.sounds.kind = modelData.kind
                    }
                }
            }

            ListView {
                id: list
                Layout.fillWidth: true
                Layout.fillHeight: true
                visible: root.studio.loaded && count > 0
                clip: true
                spacing: 2
                model: root.studio.sounds
                boundsBehavior: Flickable.StopAtBounds
                C.ScrollBar.vertical: C.ScrollBar {
                    id: listBar
                    contentItem: Rectangle {
                        implicitWidth: 4
                        radius: 2
                        color: Theme.divider
                        visible: listBar.size < 1
                    }
                }
                delegate: Rectangle {
                    id: row
                    required property int soundId
                    required property string name
                    required property string kind
                    required property string set
                    required property int scene
                    required property string sceneName
                    readonly property bool selected: root.studio.currentScene === scene && root.studio.currentId === soundId
                    width: ListView.view.width - 8
                    height: 46
                    radius: 8
                    color: selected ? Theme.controlHi : (hover.hovered ? Theme.control : "transparent")

                    // A dot for audio, a square for MIDI, so the two differ by more than colour.
                    Rectangle {
                        id: mark
                        x: 8
                        anchors.verticalCenter: parent.verticalCenter
                        width: 10
                        height: 10
                        radius: row.kind === "midi" ? 2 : 5
                        color: row.kind === "midi" ? Theme.coral : Theme.aqua
                    }
                    Column {
                        anchors.left: mark.right
                        anchors.leftMargin: 10
                        anchors.right: idText.left
                        anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        UiText {
                            width: parent.width
                            text: row.name
                            elide: Text.ElideRight
                            font.weight: Font.DemiBold
                        }
                        UiText {
                            width: parent.width
                            readonly property string what: row.set.length ? row.set : (row.kind === "midi" ? "MIDI" : "Audio")
                            text: root.manyScenes && root.studio.sounds.scene < 0 ? row.sceneName + " · " + what : what
                            elide: Text.ElideRight
                            color: Theme.fgDim
                            font.pixelSize: 12
                        }
                    }
                    UiText {
                        id: idText
                        anchors.right: parent.right
                        anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        text: "#" + (row.soundId + 1)
                        color: Theme.fgDim
                        font.pixelSize: 12
                    }
                    HoverHandler { id: hover }
                    TapHandler { onTapped: root.studio.selectEntry(row.scene, row.soundId) }
                }
            }

            Item {
                visible: root.studio.loaded && list.count === 0
                Layout.fillWidth: true
                Layout.fillHeight: true
                UiText {
                    anchors.centerIn: parent
                    text: "Nothing matches"
                    color: Theme.fgDim
                }
            }

            UiText {
                visible: root.studio.libraryNotes.length > 0
                Layout.fillWidth: true
                text: root.studio.libraryNotes.join("\n")
                wrapMode: Text.Wrap
                maximumLineCount: 4
                elide: Text.ElideRight
                color: Theme.fgDim
                font.pixelSize: 12
            }

            UiText {
                visible: !root.studio.loaded
                Layout.fillWidth: true
                Layout.fillHeight: true
                verticalAlignment: Text.AlignVCenter
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: "Open a folder of audio and MIDI files, or open any compatible audio or MIDI file."
                color: Theme.fgDim
            }
        }

        // Stays alive while hidden, so the chosen export options survive a trip to the library.
        ExportPanel {
            visible: root.showExport
            Layout.fillWidth: true
            Layout.fillHeight: true
            studio: root.studio
        }

        // Status line
        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Rectangle {
                implicitWidth: 8
                implicitHeight: 8
                radius: 4
                color: root.studio.statusIsError ? Theme.coral : Theme.mint
                visible: root.studio.status.length > 0
            }
            UiText {
                Layout.fillWidth: true
                text: root.studio.status
                wrapMode: Text.Wrap
                maximumLineCount: 3
                elide: Text.ElideRight
                color: root.studio.statusIsError ? Theme.coral : Theme.fgDim
                font.pixelSize: 12
            }
            UiText {
                visible: root.studio.notices.length > 0
                text: root.studio.notices.length + (root.studio.notices.length === 1 ? " notice" : " notices")
                color: Theme.marigold
                font.pixelSize: 12
                C.ToolTip.visible: noticeHover.hovered
                C.ToolTip.text: root.studio.notices.join("\n")
                HoverHandler { id: noticeHover }
            }
        }
    }
}
