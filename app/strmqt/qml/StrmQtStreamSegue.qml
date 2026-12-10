import QtQuick 2.0
import QtQuick.Controls 2.2
import QtQuick.Window 2.2

import SdlGamepadKeyNavigation 1.0
import Session 1.0
import SystemProperties 1.0

import StrmQt 1.0

// StrmQt fork: Moonlight's StreamSegue for StrmLight. The stream runs as
// upstream runs it; when it ends, StrmLight's launcher decides what comes
// next (the menu, or reconnecting with a growing wait) instead of an error
// dialog.
Item {
    property Session session
    property string appName
    property string stageText: qsTr("Starting %1...").arg(appName)
    property string errorText: ""
    property int endReason: 0

    Rectangle {
        anchors.fill: parent
        color: Brand.ground
    }

    function stageStarting(stage) {
        stageText = qsTr("Starting %1...").arg(stage)
    }

    function stageFailed(stage, errorCode, failingPorts) {
        errorText = qsTr("Starting %1 failed: Error %2").arg(stage).arg(errorCode)
    }

    function connectionStarted() {
        stageSpinner.visible = false
        stageLabel.visible = false
        window.visible = false
        StrmLight.streamStarted()
    }

    function displayLaunchError(text) {
        errorText = text
        console.error(text)
    }

    function sessionFinished(portTestResult) {
        endReason = session ? session.strmqtEndReason() : 0
        SdlGamepadKeyNavigation.enable()
        stackView.pop()
        window.visible = true
        StrmLight.streamEnded(endReason, errorText)
    }

    function sessionReadyForDeletion() {
        session = null
        gc()
    }

    StackView.onDeactivating: {
        toolBar.visible = true
        SdlGamepadKeyNavigation.enable()
    }

    StackView.onActivated: {
        toolBar.visible = false

        session.stageStarting.connect(stageStarting)
        session.stageFailed.connect(stageFailed)
        session.connectionStarted.connect(connectionStarted)
        session.displayLaunchError.connect(displayLaunchError)
        session.sessionFinished.connect(sessionFinished)
        session.readyForDeletion.connect(sessionReadyForDeletion)

        SystemProperties.waitForAsyncLoad()
        streamLoader.active = true
    }

    Timer {
        id: startSessionTimer
        onTriggered: {
            gc()
            session.start()
        }
    }

    Loader {
        id: streamLoader
        active: false
        asynchronous: true

        onLoaded: {
            SdlGamepadKeyNavigation.disable()

            if (!session.initialize(window)) {
                sessionFinished(0)
                sessionReadyForDeletion()
                return
            }

            stageSpinner.visible = true
            startSessionTimer.interval = 0
            for (var i = 0; i < session.launchWarnings.length; i++) {
                console.warn(session.launchWarnings[i])
            }
            startSessionTimer.start()
        }

        sourceComponent: Item {}
    }

    Column {
        anchors.centerIn: parent
        spacing: 24

        Wordmark {
            anchors.horizontalCenter: parent.horizontalCenter
        }

        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 12

            BusyIndicator {
                id: stageSpinner
                running: visible
                visible: false
            }

            Label {
                id: stageLabel
                height: stageSpinner.height
                text: stageText
                color: Brand.textMuted
                font.family: Brand.body
                font.pointSize: 18
                verticalAlignment: Text.AlignVCenter
            }
        }
    }
}
