import QtQuick 2.9
import QtQuick.Controls 2.2

import StrmQt 1.0

// StrmQt fork: a button as StrmQt draws one. Focus is an amber ring standing
// clear of the button, which lifts to 1.05; the primary button is filled amber.
Button {
    id: button
    property bool primary: false

    focusPolicy: Qt.StrongFocus
    scale: activeFocus ? 1.05 : 1.0
    Behavior on scale { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }

    leftPadding: 28
    rightPadding: 28
    topPadding: 14
    bottomPadding: 14

    contentItem: Text {
        text: button.text
        font.family: Brand.body
        font.pointSize: 15
        font.weight: Font.DemiBold
        color: !button.enabled ? Brand.textDisabled : button.primary ? Brand.amberInk : Brand.text
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    background: Item {
        implicitWidth: 200
        implicitHeight: 52

        Rectangle {
            anchors.fill: parent
            anchors.margins: -6
            radius: Brand.radiusLarge + 6
            color: "transparent"
            border.width: 3
            border.color: Brand.amber
            visible: button.activeFocus
        }

        Rectangle {
            anchors.fill: parent
            radius: Brand.radiusLarge
            color: !button.enabled ? Brand.surface
                 : button.primary ? (button.down ? Brand.amberMuted : Brand.amber)
                 : (button.down ? Brand.surfaceHigh : Brand.surfaceRaised)
            border.width: button.primary ? 0 : 1
            border.color: Brand.hairline
        }
    }

    Keys.onReturnPressed: clicked()
    Keys.onEnterPressed: clicked()
}
