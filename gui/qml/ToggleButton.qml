import QtQuick
import QtQuick.Controls.Basic as C
import AudioRoll

// A button that stays lit while its option is on. `role` says whether it is a checkbox, a radio choice or a tab.
Rectangle {
    id: root
    property string text
    property string glyph
    property bool showText: true
    property bool on: false
    property string tip
    property string name: text
    property int role: Accessible.CheckBox
    property color offColor: Theme.control
    signal clicked

    implicitWidth: content.implicitWidth + 24
    implicitHeight: 32
    radius: 8
    opacity: enabled ? 1 : 0.45
    activeFocusOnTab: true
    color: on ? Theme.ink : hover.hovered && enabled ? Theme.controlHi : offColor
    border.color: activeFocus ? Theme.fg : on ? Theme.marigold : "transparent"
    border.width: activeFocus ? 2 : 1
    Accessible.role: root.role
    Accessible.name: root.name
    Accessible.description: root.tip
    Accessible.checkable: root.role !== Accessible.Button
    Accessible.checked: root.on
    Accessible.onPressAction: clicked()
    Accessible.onToggleAction: clicked()
    Keys.onSpacePressed: clicked()
    Keys.onReturnPressed: clicked()
    Keys.onEnterPressed: clicked()

    Row {
        id: content
        anchors.centerIn: parent
        spacing: 7
        Icon {
            visible: root.glyph.length > 0
            name: root.glyph
            color: label.color
            size: 15
            anchors.verticalCenter: parent.verticalCenter
        }
        UiText {
            id: label
            visible: root.showText
            text: root.text
            color: root.on ? Theme.marigold : Theme.fg
            font.weight: Font.Medium
            anchors.verticalCenter: parent.verticalCenter
        }
    }
    HoverHandler {
        id: hover
        cursorShape: Qt.PointingHandCursor
    }
    TapHandler { onTapped: root.clicked() }
    C.ToolTip.visible: hover.hovered && root.tip.length > 0
    C.ToolTip.text: root.tip
    C.ToolTip.delay: 500
}
