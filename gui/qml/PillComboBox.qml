import QtQuick
import QtQuick.Controls.Basic as C
import AudioRoll

// Shared dropdown styling; the native ComboBox still owns selection, keyboard input, and accessibility.
C.ComboBox {
    id: control
    implicitWidth: Math.max(112, implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: 34
    leftPadding: mirrored ? 34 : 14
    rightPadding: mirrored ? 14 : 34
    topPadding: 0
    bottomPadding: 0
    hoverEnabled: true
    font.pixelSize: 13
    opacity: enabled ? 1 : 0.45

    contentItem: Text {
        text: control.displayText
        font: control.font
        color: Theme.text
        verticalAlignment: Text.AlignVCenter
        horizontalAlignment: control.mirrored ? Text.AlignRight : Text.AlignLeft
        elide: Text.ElideRight
    }
    indicator: Icon {
        x: control.mirrored ? 14 : control.width - width - 14
        y: (control.height - height) / 2
        name: "chevron-down"
        color: control.activeFocus || control.popup.visible ? Theme.cyan : Theme.textDim
        size: 14
        rotation: control.popup.visible ? 180 : 0
        Behavior on rotation { NumberAnimation { duration: 120 } }
    }
    background: Rectangle {
        radius: height / 2
        color: control.down || control.hovered ? Theme.panelHi : Theme.bgDeep
        border.color: control.activeFocus ? Theme.cyan
                      : control.popup.visible || control.hovered ? Theme.violet : Theme.stroke
        border.width: control.activeFocus ? 2 : 1
        Behavior on border.color { ColorAnimation { duration: 120 } }
    }
    delegate: C.ItemDelegate {
        id: option
        required property var model
        required property int index
        required property var modelData
        width: ListView.view.width
        height: 34
        leftPadding: 12
        rightPadding: 12
        text: control.textRole ? model[control.textRole] : option.modelData
        font.family: control.font.family
        font.pixelSize: control.font.pixelSize
        font.weight: control.currentIndex === index ? Font.DemiBold : Font.Normal
        highlighted: control.highlightedIndex === index
        hoverEnabled: true
        contentItem: Text {
            text: option.text
            font: option.font
            color: Theme.text
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
        background: Rectangle {
            radius: height / 2
            color: option.highlighted || option.hovered ? Qt.rgba(Theme.violet.r, Theme.violet.g, Theme.violet.b, 0.28)
                   : control.currentIndex === option.index ? Theme.panelHi : "transparent"
        }
    }
    popup: C.Popup {
        y: control.height + 6
        width: control.width
        height: Math.min(contentItem.implicitHeight + topPadding + bottomPadding, 300)
        padding: 6
        topMargin: 8
        bottomMargin: 8
        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            spacing: 2
            model: control.delegateModel
            currentIndex: control.highlightedIndex
            highlightMoveDuration: 0
            boundsBehavior: Flickable.StopAtBounds
            C.ScrollIndicator.vertical: C.ScrollIndicator {
                id: scrollIndicator
                contentItem: Rectangle {
                    implicitWidth: 3
                    implicitHeight: 24
                    radius: 1.5
                    color: Theme.violet
                    visible: scrollIndicator.size < 1
                    opacity: scrollIndicator.active ? 0.75 : 0.45
                }
            }
        }
        background: Rectangle {
            radius: 18
            color: Theme.panel
            border.color: Theme.stroke
        }
    }
}
