import QtQuick 2.0
import QtQuick.Controls 2.2

import AppModel 1.0
import ComputerManager 1.0

Item {
    id: segue
    property url artwork: ""
    property AppModel artworkModel
    property int appId

    Connections {
        target: segue.artworkModel
        function onArtworkAvailable(appId, image) {
            if (appId === segue.appId) segue.artwork = image
        }
    }
    property bool waitingForHost: false
    property string appName
    property var quitRunningAppFn
    property var startNextApp

    property string stageText : qsTr("Quitting %1...").arg(appName)

    ConsoleBackdrop { anchors.fill: parent; artwork: segue.artwork }
    // The host operation is already committed. Navigation resumes on completion.
    Keys.onPressed: function(event) { event.accepted = true }

    function quitAppCompleted(error)
    {
        waitingForHost = false
        // Display a failed dialog if we got an error
        if (error !== undefined) {
            errorDialog.text = error
            errorDialog.open()
            console.error(error)
            return
        }

        if (!startNextApp || !startNextApp()) stackView.pop()
    }

    StackView.onActivated: {
        // Hide the toolbar before we start loading
        toolBar.visible = false

        if (quitRunningAppFn) {
            var request = quitRunningAppFn
            quitRunningAppFn = null
            waitingForHost = true
            if (request() === false) {
                waitingForHost = false
                stackView.pop()
            }
        }
    }

    StackView.onDeactivating: {
        // Show the toolbar again
        toolBar.visible = true
    }

    Connections {
        target: segue.waitingForHost && segue.StackView.status === StackView.Active ? ComputerManager : null
        function onQuitAppCompleted(error) { segue.quitAppCompleted(error) }
    }

    ConsoleBackdrop {
        anchors.fill: parent
        artwork: window.largeGameActionLayout ? segue.artwork : ""
    }

    GameActionView {
        anchors.fill: parent
        appName: segue.appName
        artwork: segue.artwork
        status: qsTr("Quitting…")
        compactStatus: segue.stageText
        showSpinner: true
    }

    ErrorMessageDialog {
        id: errorDialog
        objectName: "quitError"
        onClosed: if (stackView.currentItem === segue) stackView.pop()
    }
}
