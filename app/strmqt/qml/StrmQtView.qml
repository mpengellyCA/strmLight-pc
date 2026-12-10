import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

import StrmQt 1.0

// StrmQt fork: StrmLight's one page, in place of Moonlight's host list and
// app grid: finding StrmQt, the code, the menu and the launcher's progress.
// What it shows comes from the StrmLight controller (controller.cpp).
FocusScope {
    id: page
    objectName: ""

    property bool started: false

    Rectangle {
        anchors.fill: parent
        color: Brand.ground
    }

    function focusFirst() {
        if (StrmLight.screen === "menu") {
            (connectButton.enabled ? connectButton : setupButton).forceActiveFocus()
        } else if (StrmLight.screen === "choose") {
            hostList.forceActiveFocus()
        } else if (StrmLight.screen === "code") {
            newCodeButton.forceActiveFocus()
        } else if (StrmLight.screen === "notFound" || StrmLight.screen === "problem") {
            searchAgainButton.forceActiveFocus()
        } else if (StrmLight.screen === "connecting") {
            cancelButton.forceActiveFocus()
        }
    }

    Connections {
        target: StrmLight
        function onChanged() { Qt.callLater(page.focusFirst) }
        function onLaunchStream(session, appName) {
            var component = Qt.createComponent("StrmQtStreamSegue.qml")
            var segue = component.createObject(stackView, { "session": session, "appName": appName })
            stackView.push(segue)
        }
    }

    StackView.onActivated: {
        if (!started) {
            started = true
            StrmLight.start()
        }
        Qt.callLater(focusFirst)
    }

    ColumnLayout {
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 900)
        spacing: 28

        Wordmark {
            Layout.alignment: Qt.AlignHCenter
            Layout.bottomMargin: 12
        }

        Text {
            id: title
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            color: Brand.text
            font.family: Brand.display
            font.weight: Font.DemiBold
            font.pointSize: 26
            text: {
                switch (StrmLight.screen) {
                case "searching": return qsTr("Looking for StrmQt")
                case "choose": return qsTr("Choose StrmQt")
                case "notFound": return qsTr("Can't find StrmQt")
                case "code": return qsTr("Type this code into StrmQt")
                case "problem": return qsTr("Pairing stopped")
                case "connected": return qsTr("Connected")
                case "connecting": return qsTr("Connecting")
                case "streaming": return qsTr("Starting the stream")
                default: return StrmLight.pairedHost ? qsTr("Ready") : qsTr("Welcome")
                }
            }
        }

        // The code, big enough to read from across the room.
        Text {
            visible: StrmLight.screen === "code"
            Layout.alignment: Qt.AlignHCenter
            text: StrmLight.code
            color: Brand.amber
            font.family: Brand.mono
            font.weight: Font.DemiBold
            font.pointSize: 72
            font.letterSpacing: 18
        }

        Text {
            visible: StrmLight.screen === "code"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            color: Brand.textMuted
            font.family: Brand.body
            font.pointSize: 15
            text: qsTr("On %1: Settings › StrmLight › Pair a StrmLight, or Pair a StrmLight on StrmQt's phone remote. "
                       + "This one code pairs both the picture and the remote.").arg(StrmLight.hostName)
        }

        Row {
            visible: StrmLight.screen === "code"
            Layout.alignment: Qt.AlignHCenter
            spacing: 48
            Tick { label: qsTr("Picture"); step: StrmLight.pictureStep }
            Tick { label: qsTr("Remote"); step: StrmLight.remoteStep }
        }

        BusyIndicator {
            visible: StrmLight.busy
            running: visible
            Layout.alignment: Qt.AlignHCenter
        }

        // The one line of trouble, a problem, or the launcher's status.
        Text {
            visible: text !== ""
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            color: StrmLight.screen === "code" ? Brand.text : Brand.textMuted
            font.family: Brand.body
            font.pointSize: 16
            text: StrmLight.message
        }

        ListView {
            id: hostList
            visible: StrmLight.screen === "choose"
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 600
            Layout.preferredHeight: Math.min(contentHeight + topMargin + bottomMargin, 360)
            // Room for the focus ring and the lift, which the clip would cut.
            topMargin: 12
            bottomMargin: 12
            spacing: 18
            clip: true
            model: StrmLight.hosts
            keyNavigationEnabled: true
            focus: visible
            // The button sits inside a full-width row so its ring and lift
            // stay clear of the list's clip.
            delegate: FocusScope {
                width: hostList.width
                height: hostButton.height
                focus: ListView.isCurrentItem

                BrandButton {
                    id: hostButton
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: parent.width - 60
                    focus: true
                    text: modelData.showAddress ? modelData.name + "  ·  " + modelData.address : modelData.name
                    onClicked: StrmLight.choose(index)
                }
            }
            KeyNavigation.down: searchAgainButton
            Keys.onReturnPressed: StrmLight.choose(currentIndex)
            Keys.onEnterPressed: StrmLight.choose(currentIndex)
        }

        Row {
            Layout.alignment: Qt.AlignHCenter
            spacing: 18

            BrandButton {
                id: connectButton
                visible: StrmLight.screen === "menu"
                primary: true
                enabled: StrmLight.canConnect
                text: StrmLight.pairedHost ? qsTr("Connect to %1").arg(StrmLight.pairedHost) : qsTr("Connect")
                onClicked: StrmLight.connectNow()
                KeyNavigation.right: setupButton
            }

            BrandButton {
                id: setupButton
                visible: StrmLight.screen === "menu"
                primary: !StrmLight.canConnect
                text: StrmLight.canConnect ? qsTr("Pair again") : qsTr("Set up")
                onClicked: StrmLight.setup()
                KeyNavigation.left: connectButton
            }

            BrandButton {
                id: newCodeButton
                visible: StrmLight.screen === "code"
                text: qsTr("New code")
                onClicked: StrmLight.newCode()
                KeyNavigation.right: otherHostButton
            }

            BrandButton {
                id: otherHostButton
                visible: StrmLight.screen === "code"
                text: qsTr("Choose another StrmQt")
                onClicked: StrmLight.chooseAgain()
                KeyNavigation.left: newCodeButton
                KeyNavigation.right: codeMenuButton
            }

            BrandButton {
                id: codeMenuButton
                visible: StrmLight.screen === "code" || StrmLight.screen === "choose"
                         || StrmLight.screen === "searching"
                text: qsTr("Cancel")
                onClicked: StrmLight.showMenu()
                KeyNavigation.left: otherHostButton.visible ? otherHostButton : null
                KeyNavigation.right: searchAgainButton.visible ? searchAgainButton : null
                KeyNavigation.up: hostList.visible ? hostList : null
            }

            BrandButton {
                id: searchAgainButton
                visible: StrmLight.screen === "notFound" || StrmLight.screen === "problem"
                         || StrmLight.screen === "choose"
                primary: StrmLight.screen !== "choose"
                text: qsTr("Search again")
                onClicked: StrmLight.search()
                KeyNavigation.up: hostList.visible ? hostList : null
                KeyNavigation.left: codeMenuButton.visible ? codeMenuButton : null
                KeyNavigation.right: cancelButton.visible ? cancelButton : null
            }

            BrandButton {
                id: cancelButton
                visible: StrmLight.screen === "connecting" || StrmLight.screen === "notFound"
                         || StrmLight.screen === "problem"
                text: StrmLight.screen === "connecting" ? qsTr("Cancel") : qsTr("Menu")
                onClicked: StrmLight.showMenu()
            }
        }
    }
}
