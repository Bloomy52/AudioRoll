import QtQuick
import QtQuick.Controls.Basic as C
import QtQuick.Dialogs
import QtQuick.Layouts
import AudioRoll

// The export cards, scrolling when the window is too short to show them all.
Flickable {
    id: root
    required property Studio studio
    contentWidth: width
    contentHeight: column.implicitHeight
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    C.ScrollBar.vertical: C.ScrollBar {}

    property int videoContainerIndex: 0
    property int videoCodecIndex: 0
    property int audioCodecIndex: 0
    property int videoSizeIndex: 1
    property int videoFpsIndex: 2
    property int hardwareAccelIndex: 0

    readonly property var containers: [
        { id: "mp4", label: "MP4 (.mp4)", filter: "MP4 video (*.mp4)" },
        { id: "mkv", label: "MKV (.mkv)", filter: "MKV video (*.mkv)" },
        { id: "mov", label: "MOV (.mov)", filter: "MOV video (*.mov)" },
        { id: "webm", label: "WebM (.webm)", filter: "WebM video (*.webm)" }
    ]
    readonly property var allVideoCodecs: [
        { id: "h264", label: "H.264" },
        { id: "h265", label: "H.265 / HEVC" },
        { id: "vp9", label: "VP9" },
        { id: "av1", label: "AV1" },
        { id: "prores", label: "ProRes" }
    ]
    readonly property var allAudioCodecs: [
        { id: "aac", label: "AAC" },
        { id: "opus", label: "Opus" },
        { id: "flac", label: "FLAC" },
        { id: "alac", label: "ALAC" },
        { id: "pcm", label: "PCM (s16le)" },
        { id: "mp3", label: "MP3" }
    ]
    readonly property var videoSizes: [
        { w: 1280, h: 720, label: "1280 × 720" },
        { w: 1920, h: 1080, label: "1920 × 1080" },
        { w: 2560, h: 1440, label: "2560 × 1440" },
        { w: 3840, h: 2160, label: "3840 × 2160" }
    ]
    readonly property var videoRates: [
        { fps: 24, label: "24 fps" },
        { fps: 30, label: "30 fps" },
        { fps: 60, label: "60 fps" },
        { fps: 120, label: "120 fps" }
    ]
    readonly property var accelModes: [
        { id: "auto", label: "Auto" },
        { id: "hardware", label: "Hardware" },
        { id: "software", label: "Software" }
    ]

    readonly property string currentContainerId: containers[videoContainerIndex].id
    readonly property var availableVideoCodecs: allVideoCodecs.filter(
        c => studio.isVideoCodecSupported(c.id, currentContainerId))
    readonly property var availableAudioCodecs: allAudioCodecs.filter(
        c => studio.isAudioCodecSupported(c.id, currentContainerId))

    onVideoContainerIndexChanged: {
        if (videoCodecIndex >= availableVideoCodecs.length) videoCodecIndex = 0
        if (audioCodecIndex >= availableAudioCodecs.length) audioCodecIndex = 0
    }

    ColumnLayout {
        id: column
        width: root.width
        spacing: 12

        Text {
            text: "Export"
            color: Theme.text
            font.pixelSize: 18
            font.weight: Font.Bold
        }

        ExportCard {
            Layout.fillWidth: true
            title: "Render WAV"
            glyph: "wave"
            tint: Theme.cyan
            blurb: root.studio.currentKind === "midi"
                ? "Render the synthesized MIDI track to a stereo 16-bit WAV."
                : "Export stereo 16-bit WAV at the source sample rate, preserving any loop markers."
            lockedText: "Select an audio or MIDI file first."
            unlocked: root.studio.canRenderWav && !root.studio.busy
            actionText: "Render WAV…"
            onActivated: {
                wavDialog.currentFolder = root.studio.suggestedFolder()
                wavDialog.currentFile = root.studio.suggestedName("wav")
                wavDialog.open()
            }
        }

        ExportCard {
            Layout.fillWidth: true
            title: "Export video"
            glyph: "play"
            tint: Theme.violet
            blurb: root.studio.currentKind === "midi" || root.studio.usingMidi
                ? "Film the falling piano roll with the audio track using FFmpeg."
                : "Film the spectrum roll falling to the music using FFmpeg."
            lockedText: !root.studio.hasVideoEncoder
                ? "Video is encoded by ffmpeg, which was not found. Install it (brew install ffmpeg, or winget install ffmpeg) and reopen the app."
                : root.studio.analysing ? "Wait for the audio analysis to finish."
                : "Select an audio or MIDI file first."
            unlocked: root.studio.canExportVideo && root.studio.hasVideoEncoder && !root.studio.busy
            actionText: "Export video…"
            onActivated: {
                const ext = root.currentContainerId
                videoDialog.nameFilters = [root.containers[root.videoContainerIndex].filter]
                videoDialog.defaultSuffix = ext
                videoDialog.currentFolder = root.studio.suggestedFolder()
                videoDialog.currentFile = root.studio.suggestedName(ext)
                videoDialog.open()
            }

            RowLayout {
                Layout.fillWidth: true
                Text { text: "Container"; color: Theme.textDim; font.pixelSize: 12; Layout.fillWidth: true }
                PillComboBox {
                    implicitWidth: 146
                    implicitHeight: 30
                    font.pixelSize: 12
                    model: root.containers.map(c => c.label)
                    currentIndex: root.videoContainerIndex
                    Accessible.name: "Video container"
                    onActivated: index => root.videoContainerIndex = index
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: "Video codec"; color: Theme.textDim; font.pixelSize: 12; Layout.fillWidth: true }
                PillComboBox {
                    implicitWidth: 146
                    implicitHeight: 30
                    font.pixelSize: 12
                    model: root.availableVideoCodecs.map(c => c.label)
                    currentIndex: Math.min(root.videoCodecIndex, Math.max(0, model.length - 1))
                    Accessible.name: "Video codec"
                    onActivated: index => root.videoCodecIndex = index
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: "Audio codec"; color: Theme.textDim; font.pixelSize: 12; Layout.fillWidth: true }
                PillComboBox {
                    implicitWidth: 146
                    implicitHeight: 30
                    font.pixelSize: 12
                    model: root.availableAudioCodecs.map(c => c.label)
                    currentIndex: Math.min(root.audioCodecIndex, Math.max(0, model.length - 1))
                    Accessible.name: "Audio codec"
                    onActivated: index => root.audioCodecIndex = index
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: "Resolution"; color: Theme.textDim; font.pixelSize: 12; Layout.fillWidth: true }
                PillComboBox {
                    implicitWidth: 146
                    implicitHeight: 30
                    font.pixelSize: 12
                    model: root.videoSizes.map(s => s.label)
                    currentIndex: root.videoSizeIndex
                    Accessible.name: "Video resolution"
                    onActivated: index => root.videoSizeIndex = index
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: "Frame rate"; color: Theme.textDim; font.pixelSize: 12; Layout.fillWidth: true }
                PillComboBox {
                    implicitWidth: 146
                    implicitHeight: 30
                    font.pixelSize: 12
                    model: root.videoRates.map(r => r.label)
                    currentIndex: root.videoFpsIndex
                    Accessible.name: "Video frame rate"
                    onActivated: index => root.videoFpsIndex = index
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: "Acceleration"; color: Theme.textDim; font.pixelSize: 12; Layout.fillWidth: true }
                PillComboBox {
                    implicitWidth: 146
                    implicitHeight: 30
                    font.pixelSize: 12
                    model: root.accelModes.map(a => a.label)
                    currentIndex: root.hardwareAccelIndex
                    Accessible.name: "Hardware acceleration"
                    onActivated: index => root.hardwareAccelIndex = index
                }
            }
        }

        FileDialog {
            id: wavDialog
            title: "Render WAV"
            fileMode: FileDialog.SaveFile
            nameFilters: ["WAV audio (*.wav)"]
            defaultSuffix: "wav"
            onAccepted: root.studio.renderWav(selectedFile)
        }
        FileDialog {
            id: videoDialog
            title: "Export video"
            fileMode: FileDialog.SaveFile
            nameFilters: ["MP4 video (*.mp4)"]
            defaultSuffix: "mp4"
            onAccepted: {
                const sz = root.videoSizes[root.videoSizeIndex]
                const fps = root.videoRates[root.videoFpsIndex].fps
                const vCodec = root.availableVideoCodecs[Math.min(root.videoCodecIndex, root.availableVideoCodecs.length - 1)].id
                const aCodec = root.availableAudioCodecs[Math.min(root.audioCodecIndex, root.availableAudioCodecs.length - 1)].id
                const hw = root.accelModes[root.hardwareAccelIndex].id
                root.studio.exportVideo(selectedFile, sz.w, sz.h, fps, root.currentContainerId, vCodec, aCodec, hw)
            }
        }
    }
}
