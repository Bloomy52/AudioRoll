import QtQuick
import QtQuick.Controls.Basic as C
import AudioRoll

Item {
    id: root
    property string text
    property bool primary: false
    property string tip
    signal clicked

    implicitWidth: label.implicitWidth + 28
    implicitHeight: 34
    opacity: enabled ? 1 : 0.45
    activeFocusOnTab: true
    Accessible.role: Accessible.Button
    Accessible.name: text
    Accessible.onPressAction: if (enabled) clicked()
    Keys.onSpacePressed: if (enabled) clicked()
    Keys.onReturnPressed: if (enabled) clicked()
    Keys.onEnterPressed: if (enabled) clicked()

    Rectangle {
        anchors.fill: parent
        radius: 8
        color: {
            const lit = mouse.containsMouse && root.enabled
            if (root.primary)
                return lit ? Qt.lighter(Theme.marigold, 1.08) : Theme.marigold
            return lit ? Theme.controlHi : Theme.control
        }
        border.color: Theme.fg
        border.width: root.activeFocus ? 2 : 0
    }
    UiText {
        id: label
        anchors.centerIn: parent
        width: Math.min(implicitWidth, root.width - 8)
        elide: Text.ElideRight
        text: root.text
        color: root.primary ? Theme.ink : Theme.fg
        font.weight: root.primary ? Font.DemiBold : Font.Medium
    }
    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: if (root.enabled) root.clicked()
    }
    C.ToolTip.visible: mouse.containsMouse && root.tip.length > 0
    C.ToolTip.text: root.tip
    C.ToolTip.delay: 500
}
