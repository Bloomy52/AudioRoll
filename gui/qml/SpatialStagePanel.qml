import QtQuick
import QtQuick.Controls.Basic as C
import QtQuick.Layouts
import AudioRoll

// Collapsible macOS AVFoundation spatial audio inspector: 2D soundstage radar, room acoustics, and source elevation.
Rectangle {
    id: root
    required property Studio studio
    signal closeRequested

    property int selectedIndex: 0
    readonly property var sources: studio.spatialSources
    readonly property var selectedSource: selectedIndex >= 0 && selectedIndex < sources.length ? sources[selectedIndex] : null

    onSourcesChanged: {
        if (sources.length === 0) selectedIndex = -1
        else if (selectedIndex < 0 || selectedIndex >= sources.length) selectedIndex = 0
    }

    color: Theme.surface

    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1
        color: Theme.divider
    }

    Flickable {
        anchors.fill: parent
        anchors.margins: 14
        contentWidth: width
        contentHeight: contentColumn.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        C.ScrollBar.vertical: C.ScrollBar {}

        ColumnLayout {
            id: contentColumn
            width: parent.width
            spacing: 12

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Icon {
                    name: "spatial"
                    color: root.studio.spatialEnabled ? Theme.marigold : Theme.fgDim
                    size: 18
                }
                UiText {
                    Layout.fillWidth: true
                    text: "Spatial Stage"
                    font.family: Theme.displayFont
                    font.pixelSize: 18
                    font.weight: Font.Bold
                }
                ToggleButton {
                    text: root.studio.spatialEnabled ? "On" : "Off"
                    on: root.studio.spatialEnabled
                    onClicked: root.studio.spatialEnabled = !root.studio.spatialEnabled
                    tip: "Render 3D binaural spatial audio using macOS AVFoundation."
                }
            }

            UiText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.fgDim
                font.pixelSize: 12
                text: root.studio.currentKind === "midi"
                    ? "Drag MIDI tracks around the listener. Exports render binaural 3D audio when Spatial is On."
                    : (root.studio.spatialOriginalMix
                        ? "Original mix: every channel plays from the speaker its stream was mixed for, with no added room."
                        : (root.studio.sourceChannels > 2
                            ? "All " + root.studio.sourceChannels + " audio channels are placed as virtual surround speakers."
                            : "Places stereo channels in a 3D acoustic room. Drag nodes to customize."))
            }

            // 2D Top-Down Soundstage Radar
            Rectangle {
                id: stageBox
                Layout.fillWidth: true
                implicitHeight: width
                radius: 14
                color: Theme.ink
                border.color: root.studio.spatialEnabled ? Theme.divider : Theme.control
                border.width: 1
                opacity: root.studio.spatialEnabled ? 1.0 : 0.65

                readonly property real maxDist: 3.5
                readonly property real pad: 24
                readonly property real cx: width / 2
                readonly property real cy: height / 2
                readonly property real maxR: Math.max(20, Math.min(width, height) / 2 - pad)

                Canvas {
                    id: radarGrid
                    anchors.fill: parent
                    onWidthChanged: requestPaint()
                    onHeightChanged: requestPaint()
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        const cx = stageBox.cx
                        const cy = stageBox.cy
                        const maxR = stageBox.maxR

                        // Forward listening cone
                        ctx.beginPath()
                        ctx.moveTo(cx, cy)
                        ctx.arc(cx, cy, maxR, -Math.PI * 0.72, -Math.PI * 0.28, false)
                        ctx.closePath()
                        ctx.fillStyle = "rgba(111, 227, 212, 0.06)"
                        ctx.fill()

                        // Concentric meter rings
                        ctx.strokeStyle = "rgba(180, 190, 240, 0.16)"
                        ctx.lineWidth = 1
                        for (let r = 1; r <= 3; ++r) {
                            ctx.beginPath()
                            ctx.arc(cx, cy, maxR * (r / 3.0), 0, Math.PI * 2)
                            ctx.stroke()
                        }

                        // Crosshairs
                        ctx.beginPath()
                        ctx.moveTo(cx - maxR, cy)
                        ctx.lineTo(cx + maxR, cy)
                        ctx.moveTo(cx, cy - maxR)
                        ctx.lineTo(cx, cy + maxR)
                        ctx.stroke()
                    }
                }

                UiText {
                    anchors.top: parent.top
                    anchors.topMargin: 6
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: "FRONT"
                    font.pixelSize: 10
                    font.weight: Font.DemiBold
                    color: Theme.fgDim
                }
                UiText {
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 6
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: "REAR"
                    font.pixelSize: 10
                    color: Theme.fgDim
                }
                UiText {
                    anchors.left: parent.left
                    anchors.leftMargin: 7
                    anchors.verticalCenter: parent.verticalCenter
                    text: "L"
                    font.pixelSize: 10
                    color: Theme.fgDim
                }
                UiText {
                    anchors.right: parent.right
                    anchors.rightMargin: 7
                    anchors.verticalCenter: parent.verticalCenter
                    text: "R"
                    font.pixelSize: 10
                    color: Theme.fgDim
                }

                // Listener marker at center
                Rectangle {
                    x: stageBox.cx - width / 2
                    y: stageBox.cy - height / 2
                    width: 18
                    height: 18
                    radius: 9
                    color: Theme.control
                    border.color: Theme.aqua
                    border.width: 2
                    Rectangle {
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.top: parent.top
                        anchors.topMargin: -4
                        width: 6
                        height: 6
                        radius: 3
                        color: Theme.aqua
                    }
                }

                // Draggable spatial source nodes
                Repeater {
                    // Integer model: delegates survive per-drag source updates
                    // (a list model would recreate them and cancel the mouse grab).
                    model: root.sources.length
                    delegate: Item {
                        id: node
                        required property int index
                        readonly property var src: root.sources[index] ?? ({
                            index: index, id: index, name: "", azimuth: 0, elevation: 0,
                            distance: 1, muted: false, lfe: false, color: "transparent"
                        })
                        readonly property real spread: root.studio.spatialSpread
                        readonly property real effAzRad: Math.max(-Math.PI, Math.min(Math.PI, (src.azimuth * spread) * Math.PI / 180.0))
                        readonly property real normDist: Math.max(0.14, Math.min(1.0, src.distance / stageBox.maxDist))
                        readonly property real px: stageBox.cx + stageBox.maxR * normDist * Math.sin(effAzRad)
                        readonly property real py: stageBox.cy - stageBox.maxR * normDist * Math.cos(effAzRad)
                        readonly property bool selected: root.selectedIndex === src.index

                        x: px - width / 2
                        y: py - height / 2
                        width: 28
                        height: 28
                        z: selected ? 3 : 1

                        Rectangle {
                            anchors.centerIn: parent
                            width: node.selected ? 24 : 20
                            height: width
                            radius: width / 2
                            color: node.src.muted ? Theme.control : node.src.color
                            opacity: node.src.muted ? 0.45 : 0.92
                            border.color: node.selected ? Theme.fg : Theme.ink
                            border.width: node.selected ? 2 : 1.5

                            UiText {
                                anchors.centerIn: parent
                                text: root.studio.currentKind === "midi"
                                    ? String(node.src.id + 1)
                                    : String(node.src.name).slice(0, 2)
                                font.pixelSize: 10
                                font.weight: Font.Bold
                                color: node.src.muted ? Theme.fgDim : Theme.ink
                            }
                        }

                        MouseArea {
                            id: dragArea
                            anchors.fill: parent
                            hoverEnabled: true
                            // LFE carries no direction: it feeds the subwoofer/LFE output directly, so it can't be moved.
                            cursorShape: node.src.lfe ? Qt.PointingHandCursor : Qt.OpenHandCursor
                            onPressed: mouse => {
                                root.selectedIndex = node.src.index
                                if (!node.src.lfe) cursorShape = Qt.ClosedHandCursor
                            }
                            onReleased: cursorShape = node.src.lfe ? Qt.PointingHandCursor : Qt.OpenHandCursor
                            onDoubleClicked: root.studio.setSpatialSourceMuted(node.src.index, !node.src.muted)
                            onPositionChanged: mouse => {
                                if (!pressed || node.src.lfe) return
                                const pt = mapToItem(stageBox, mouse.x, mouse.y)
                                const dx = pt.x - stageBox.cx
                                const dy = stageBox.cy - pt.y
                                const r = Math.sqrt(dx * dx + dy * dy)
                                const clampedR = Math.max(stageBox.maxR * 0.14, Math.min(stageBox.maxR, r))
                                const dist = (clampedR / stageBox.maxR) * stageBox.maxDist
                                const effAzDeg = Math.atan2(dx, dy) * 180.0 / Math.PI
                                const sp = Math.max(0.2, root.studio.spatialSpread)
                                const az = Math.max(-180.0, Math.min(180.0, effAzDeg / sp))
                                root.studio.setSpatialSourcePosition(node.src.index, az, node.src.elevation, dist)
                            }
                        }

                        C.ToolTip.visible: dragArea.containsMouse && !dragArea.pressed
                        C.ToolTip.text: node.src.name
                            + (node.src.lfe ? " · non-directional"
                                            : " · " + Math.round(node.src.azimuth) + "°"
                                              + " · " + node.src.distance.toFixed(1) + " m")
                            + (node.src.muted ? " (muted)" : "")
                    }
                }
            }

            // Stage Controls
            RowLayout {
                Layout.fillWidth: true
                UiText { text: "Layout"; Layout.fillWidth: true }
                PillComboBox {
                    // Audio streams offer "Original mix" first: channels at the speakers their stream declares,
                    // with no added room or widening. It is the default for every opened audio stream.
                    readonly property bool hasOriginal: root.studio.spatialOriginalMixAvailable
                    implicitWidth: 156
                    model: hasOriginal ? [root.studio.spatialOriginalMixEdited ? "Original mix (edited)" : "Original mix",
                                          "Stage Arc", "Wide 360°", "Studio Monitors"]
                                       : ["Stage Arc", "Wide 360°", "Studio Monitors"]
                    currentIndex: !hasOriginal ? root.studio.spatialPreset
                                : (root.studio.spatialOriginalMix ? 0 : root.studio.spatialPreset + 1)
                    Accessible.name: "Spatial layout preset"
                    onActivated: index => {
                        if (!hasOriginal) root.studio.spatialPreset = index
                        else if (index === 0) root.studio.restoreOriginalMix() // Also snaps moved speakers back.
                        else root.studio.spatialPreset = index - 1
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                UiText { text: "Room"; Layout.fillWidth: true }
                PillComboBox {
                    implicitWidth: 156
                    model: ["Dry (Studio)", "Medium Room", "Concert Hall", "Cathedral"]
                    currentIndex: root.studio.spatialRoom
                    Accessible.name: "Spatial room acoustics"
                    onActivated: index => root.studio.spatialRoom = index
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 4
                RowLayout {
                    Layout.fillWidth: true
                    UiText { text: "Width"; Layout.fillWidth: true }
                    UiText {
                        text: Math.round(root.studio.spatialSpread * 100) + "%"
                        color: Theme.fgDim
                        font.pixelSize: 12
                    }
                }
                C.Slider {
                    id: spreadSlider
                    Layout.fillWidth: true
                    from: 0.3
                    to: 1.8
                    value: root.studio.spatialSpread
                    onMoved: root.studio.spatialSpread = value
                    Accessible.name: "Spatial width"
                    background: Rectangle {
                        x: spreadSlider.leftPadding
                        y: spreadSlider.topPadding + spreadSlider.availableHeight / 2 - height / 2
                        width: spreadSlider.availableWidth
                        height: 4
                        radius: 2
                        color: Theme.ink
                        Rectangle {
                            width: spreadSlider.visualPosition * parent.width
                            height: parent.height
                            radius: 2
                            color: Theme.marigold
                        }
                    }
                    handle: Rectangle {
                        x: spreadSlider.leftPadding + spreadSlider.visualPosition * (spreadSlider.availableWidth - width)
                        y: spreadSlider.topPadding + spreadSlider.availableHeight / 2 - height / 2
                        width: 14
                        height: 14
                        radius: 7
                        color: Theme.marigold
                        border.color: Theme.fg
                        border.width: spreadSlider.visualFocus ? 2 : 0
                    }
                }
            }

            UiText {
                visible: root.studio.spatialSupported
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: Theme.fgDim
                font.pixelSize: 11
                text: "Outputs 5.1 surround via AVSampleBufferAudioRenderer so macOS Control Center enables AirPods Spatial Audio (Fixed & Head Tracked)."
            }

            Rectangle {
                visible: root.selectedSource !== null
                Layout.fillWidth: true
                implicitHeight: 1
                color: Theme.divider
            }

            // Selected Source Inspector
            ColumnLayout {
                visible: root.selectedSource !== null
                Layout.fillWidth: true
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    Rectangle {
                        width: 10
                        height: 10
                        radius: 5
                        color: root.selectedSource ? root.selectedSource.color : Theme.aqua
                    }
                    UiText {
                        Layout.fillWidth: true
                        text: root.selectedSource ? root.selectedSource.name : ""
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }
                    ToggleButton {
                        text: root.selectedSource && root.selectedSource.muted ? "Muted" : "Mute"
                        on: root.selectedSource ? root.selectedSource.muted : false
                        onClicked: {
                            if (root.selectedSource) {
                                root.studio.setSpatialSourceMuted(root.selectedSource.index, !root.selectedSource.muted)
                            }
                        }
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    UiText { text: "Elevation"; Layout.fillWidth: true; color: Theme.fgDim; font.pixelSize: 12 }
                    UiText {
                        text: root.selectedSource ? Math.round(root.selectedSource.elevation) + "°" : "0°"
                        color: Theme.fgDim
                        font.pixelSize: 12
                    }
                }
                C.Slider {
                    id: elevSlider
                    Layout.fillWidth: true
                    enabled: root.selectedSource !== null && !root.selectedSource.lfe
                    from: -45
                    to: 60
                    value: root.selectedSource ? root.selectedSource.elevation : 0
                    onMoved: {
                        if (root.selectedSource) {
                            root.studio.setSpatialSourcePosition(root.selectedSource.index,
                                                                 root.selectedSource.azimuth,
                                                                 value,
                                                                 root.selectedSource.distance)
                        }
                    }
                    Accessible.name: "Selected source elevation"
                    background: Rectangle {
                        x: elevSlider.leftPadding
                        y: elevSlider.topPadding + elevSlider.availableHeight / 2 - height / 2
                        width: elevSlider.availableWidth
                        height: 4
                        radius: 2
                        color: Theme.ink
                        Rectangle {
                            width: elevSlider.visualPosition * parent.width
                            height: parent.height
                            radius: 2
                            color: Theme.aqua
                        }
                    }
                    handle: Rectangle {
                        x: elevSlider.leftPadding + elevSlider.visualPosition * (elevSlider.availableWidth - width)
                        y: elevSlider.topPadding + elevSlider.availableHeight / 2 - height / 2
                        width: 14
                        height: 14
                        radius: 7
                        color: Theme.aqua
                        border.color: Theme.fg
                        border.width: elevSlider.visualFocus ? 2 : 0
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                PillButton {
                    Layout.fillWidth: true
                    text: "Reset stage"
                    enabled: root.sources.length > 0
                    onClicked: root.studio.resetSpatialPositions()
                }
                PillButton {
                    text: "Done"
                    onClicked: root.closeRequested()
                }
            }
        }
    }
}
