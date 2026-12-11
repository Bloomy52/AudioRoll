import QtQuick
import QtQuick.Controls.Basic as C
import QtQuick.Layouts
import AudioRoll

Rectangle {
    id: root
    required property Studio studio
    signal openRequested
    signal openFolderRequested
    readonly property bool manyScenes: studio.scenes.length > 1

    radius: Theme.radius
    color: Theme.panel
    border.color: Theme.stroke

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 14
        spacing: 12

        RowLayout {
            Text {
                text: "Library"
                color: Theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
                Layout.fillWidth: true
            }
            Text {
                visible: root.studio.loaded
                text: root.studio.sounds.count + (root.studio.sounds.count === 1 ? " item" : " items")
                color: Theme.textFaint
                font.pixelSize: 12
            }
        }

        PillComboBox {
            id: scenePicker
            visible: root.manyScenes
            Layout.fillWidth: true
            implicitHeight: 38
            Accessible.name: qsTr("Folder")
            model: ["All folders"].concat(root.studio.scenes)
            currentIndex: root.studio.sounds.scene + 1
            onActivated: index => root.studio.sounds.scene = index - 1
            Connections {
                target: root.studio
                function onLibraryChanged() { scenePicker.currentIndex = 0 }
            }
            font.pixelSize: 13
        }

        C.TextField {
            id: search
            Layout.fillWidth: true
            enabled: root.studio.loaded
            placeholderText: "Search by name or format"
            placeholderTextColor: Theme.textFaint
            color: Theme.text
            font.pixelSize: 13
            leftPadding: 38
            selectByMouse: true
            onTextChanged: root.studio.sounds.text = text
            Keys.onEscapePressed: focus = false
            onAccepted: focus = false
            Connections {
                target: root.studio
                function onLibraryChanged() { search.text = "" }
            }
            background: Rectangle {
                implicitHeight: 38
                radius: 19
                color: Theme.bgDeep
                border.color: search.activeFocus ? Theme.violet : Theme.stroke
                Text {
                    text: "⌕"
                    color: Theme.textDim
                    font.pixelSize: 20
                    x: 14
                    anchors.verticalCenter: parent.verticalCenter
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 46
            radius: 23
            color: Theme.bgDeep
            border.color: Theme.stroke
            opacity: root.studio.loaded ? 1 : 0.4

            Row {
                anchors.fill: parent
                anchors.margins: 3
                Repeater {
                    id: tabs
                    model: [
                        { label: "All", kind: "", count: root.studio.audioCount + root.studio.midiCount },
                        { label: "Audio", kind: "audio", count: root.studio.audioCount },
                        { label: "MIDI", kind: "midi", count: root.studio.midiCount }
                    ]
                    delegate: Item {
                        required property var modelData
                        readonly property bool active: root.studio.sounds.kind === modelData.kind
                        width: parent.width / tabs.count
                        height: parent.height
                        Rectangle {
                            anchors.fill: parent
                            radius: height / 2
                            visible: parent.active
                            gradient: Gradient {
                                orientation: Gradient.Horizontal
                                GradientStop { position: 0; color: Theme.accent }
                                GradientStop { position: 1; color: Theme.violet }
                            }
                        }
                        Column {
                            anchors.centerIn: parent
                            width: parent.width - 6
                            Text {
                                width: parent.width
                                horizontalAlignment: Text.AlignHCenter
                                text: modelData.label
                                elide: Text.ElideRight
                                color: parent.parent.active ? "white" : Theme.textDim
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                            }
                            Text {
                                width: parent.width
                                horizontalAlignment: Text.AlignHCenter
                                visible: root.studio.loaded
                                text: modelData.count
                                color: parent.parent.active ? "white" : Theme.textFaint
                                opacity: parent.parent.active ? 0.85 : 1
                                font.pixelSize: 10
                            }
                        }
                        MouseArea {
                            anchors.fill: parent
                            enabled: root.studio.loaded
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.studio.sounds.kind = modelData.kind
                        }
                    }
                }
            }
        }

        ListView {
            id: list
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.studio.loaded
            clip: true
            spacing: 2
            model: root.studio.sounds
            boundsBehavior: Flickable.StopAtBounds
            C.ScrollBar.vertical: C.ScrollBar {
                contentItem: Rectangle { implicitWidth: 4; radius: 2; color: Theme.stroke }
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
                height: 52
                radius: 10
                color: selected ? Theme.panelHi : (hover.hovered ? "#0affffff" : "transparent")
                border.color: selected ? Theme.violet : "transparent"

                Rectangle {
                    visible: row.selected
                    width: 3
                    height: parent.height - 20
                    radius: 2
                    anchors.verticalCenter: parent.verticalCenter
                    gradient: Gradient {
                        GradientStop { position: 0; color: Theme.accent }
                        GradientStop { position: 1; color: Theme.violet }
                    }
                }
                Rectangle {
                    id: badge
                    x: 14
                    anchors.verticalCenter: parent.verticalCenter
                    width: 32
                    height: 32
                    radius: 10
                    color: Qt.rgba(tint.r, tint.g, tint.b, 0.16)
                    readonly property color tint: row.kind === "midi" ? Theme.accent : Theme.cyan
                    Icon {
                        anchors.centerIn: parent
                        name: row.kind === "midi" ? "notes" : "wave"
                        color: badge.tint
                        size: 17
                    }
                }
                Column {
                    anchors.left: badge.right
                    anchors.leftMargin: 12
                    anchors.right: idText.left
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: 2
                    Text {
                        width: parent.width
                        text: row.name
                        elide: Text.ElideRight
                        color: Theme.text
                        font.pixelSize: 13
                        font.weight: Font.DemiBold
                    }
                    Text {
                        width: parent.width
                        readonly property string what: row.set.length ? row.set : (row.kind === "midi" ? "MIDI" : "Audio")
                        text: root.manyScenes && root.studio.sounds.scene < 0 ? row.sceneName + " · " + what : what
                        elide: Text.ElideRight
                        color: Theme.textFaint
                        font.pixelSize: 11
                    }
                }
                Text {
                    id: idText
                    anchors.right: parent.right
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    text: "#" + (row.soundId + 1)
                    color: Theme.textFaint
                    font.pixelSize: 11
                    font.family: "Menlo"
                }
                HoverHandler { id: hover }
                TapHandler { onTapped: root.studio.selectEntry(row.scene, row.soundId) }
            }
        }

        Item {
            visible: root.studio.loaded && list.count === 0
            Layout.fillWidth: true
            Layout.fillHeight: true
            Text {
                anchors.centerIn: parent
                text: "Nothing matches"
                color: Theme.textFaint
                font.pixelSize: 13
            }
        }

        Text {
            visible: root.studio.libraryNotes.length > 0
            Layout.fillWidth: true
            text: root.studio.libraryNotes.join("\n")
            wrapMode: Text.Wrap
            maximumLineCount: 4
            elide: Text.ElideRight
            color: Theme.textFaint
            font.pixelSize: 11
        }

        ColumnLayout {
            visible: !root.studio.loaded
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14
            Item { Layout.fillHeight: true }
            Icon {
                Layout.alignment: Qt.AlignHCenter
                name: "note"
                size: 54
                color: Theme.violet
            }
            Text {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.WordWrap
                text: "Open a folder of audio and MIDI files, or open any compatible audio or MIDI file."
                color: Theme.textDim
                font.pixelSize: 13
            }
            PillButton {
                Layout.alignment: Qt.AlignHCenter
                text: "Open file"
                primary: true
                onClicked: root.openRequested()
            }
            PillButton {
                Layout.alignment: Qt.AlignHCenter
                text: "Open folder"
                onClicked: root.openFolderRequested()
            }
            Item { Layout.fillHeight: true }
        }
    }
}
