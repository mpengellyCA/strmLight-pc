import QtQuick 2.9
import QtQuick.Controls 2.2

import StrmQt 1.0

// StrmQt fork: one half of pairing on the code screen: waiting, trouble or done.
Row {
    property string label
    property string step: "waiting"

    spacing: 12

    Rectangle {
        width: 28
        height: 28
        radius: 14
        anchors.verticalCenter: parent.verticalCenter
        color: step === "done" ? Brand.amber : "transparent"
        border.width: 2
        border.color: step === "done" ? Brand.amber : step === "trouble" ? Brand.textFaint : Brand.hairline

        Text {
            anchors.centerIn: parent
            text: step === "done" ? "✓" : step === "trouble" ? "!" : ""
            color: step === "done" ? Brand.amberInk : Brand.text
            font.family: Brand.body
            font.pointSize: 13
            font.weight: Font.Bold
        }

        BusyIndicator {
            anchors.centerIn: parent
            width: 40
            height: 40
            running: step === "waiting"
            visible: running
        }
    }

    Text {
        anchors.verticalCenter: parent.verticalCenter
        text: label
        color: step === "done" ? Brand.text : Brand.textMuted
        font.family: Brand.body
        font.pointSize: 16
    }
}
