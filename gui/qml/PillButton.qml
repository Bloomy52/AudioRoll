import QtQuick
import QtQuick.Controls.Basic as C
import AudioRoll

Item {
    id: root
    property string text
    property string glyph
    property bool primary: false
    property string tip
    signal clicked

    implicitWidth: content.implicitWidth + 32
    implicitHeight: 38
    opacity: enabled ? 1 : 0.38
    activeFocusOnTab: true
    Accessible.role: Accessible.Button
    Accessible.name: text
    Accessible.onPressAction: if (enabled) clicked()
    Keys.onSpacePressed: if (enabled) clicked()
    Keys.onReturnPressed: if (enabled) clicked()
    Keys.onEnterPressed: if (enabled) clicked()

    Rectangle {
        anchors.fill: parent
        radius: height / 2
        color: mouse.containsMouse && root.enabled ? Theme.panelHi : Theme.panel
        border.color: root.activeFocus ? Theme.cyan : mouse.containsMouse && root.enabled ? Theme.violet : Theme.stroke
        border.width: root.activeFocus ? 2 : 1
        visible: !root.primary
        Behavior on border.color { ColorAnimation { duration: 120 } }
    }
    Rectangle {
        anchors.fill: parent
        radius: height / 2
        visible: root.primary
        border.color: Theme.cyan
        border.width: root.activeFocus ? 2 : 0
        gradient: Gradient {
            orientation: Gradient.Horizontal
            GradientStop { position: 0; color: mouse.containsMouse && root.enabled ? "#ff72b8" : Theme.accent }
            GradientStop { position: 1; color: mouse.containsMouse && root.enabled ? "#9477ff" : Theme.violet }
        }
    }
    Row {
        id: content
        anchors.centerIn: parent
        spacing: 8
        Icon {
            visible: root.glyph.length > 0
            name: root.glyph
            color: root.primary ? "white" : Theme.cyan
            size: 16
            anchors.verticalCenter: parent.verticalCenter
        }
        Text {
            text: root.text
            color: root.primary ? "white" : Theme.text
            font.pixelSize: 13
            font.weight: Font.DemiBold
            anchors.verticalCenter: parent.verticalCenter
        }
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
