import QtQuick
import QtQuick.Layouts
import AudioRoll

// One kind of export: what it makes, its options, and the button. When locked it says what is missing.
ColumnLayout {
    id: root
    property string title
    property string blurb
    property string lockedText
    property string actionText: "Export"
    property bool unlocked: true
    property bool emphasised: false
    default property alias options: optionsColumn.data
    signal activated

    spacing: 10

    UiText {
        Layout.fillWidth: true
        text: root.title
        font.family: Theme.displayFont
        font.pixelSize: 18
        font.weight: Font.DemiBold
    }
    UiText {
        Layout.fillWidth: true
        text: root.unlocked ? root.blurb : root.lockedText
        wrapMode: Text.WordWrap
        lineHeight: 1.15
        color: root.unlocked ? Theme.fgDim : Theme.marigold
    }
    ColumnLayout {
        id: optionsColumn
        Layout.fillWidth: true
        spacing: 8
        visible: children.length > 0
        enabled: root.unlocked
        opacity: root.unlocked ? 1 : 0.45
    }
    PillButton {
        Layout.fillWidth: true
        implicitHeight: 38
        text: root.actionText
        primary: root.emphasised && root.unlocked
        enabled: root.unlocked
        onClicked: root.activated()
    }
}
