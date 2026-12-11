import QtQuick
import QtQuick.Effects
import AudioRoll

// A roll is drawn square; this rounds its corners to match the panels around it and gives it a border.
Item {
    id: root
    default property alias content: stage.data

    Item {
        id: stage
        anchors.fill: parent
        layer.enabled: true
        layer.effect: MultiEffect {
            maskEnabled: true
            maskSource: mask
            maskThresholdMin: 0.5
            maskSpreadAtMin: 1.0
        }

        Rectangle {
            anchors.fill: parent
            color: "#0b0919"
        }
    }
    Item {
        id: mask
        anchors.fill: parent
        layer.enabled: true
        visible: false
        Rectangle {
            anchors.fill: parent
            radius: Theme.radius
            antialiasing: true
        }
    }
    Rectangle {
        anchors.fill: parent
        radius: Theme.radius
        color: "transparent"
        border.color: Theme.stroke
    }
}
