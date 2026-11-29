import QtQuick 2.0
import QtQuick.Controls 2.2

import AppModel 1.0
import SdlGamepadKeyNavigation 1.0
import Session 1.0
import SystemProperties 1.0
import StreamingPreferences 1.0
import "ConsoleStyle.js" as Style

Item {
    id: segue
    property url artwork: ""
    property AppModel artworkModel
    property int appId
    property Session session
    property string appName
    property string stageText: ""
    property bool isResume : false
    property bool quitAfter : false
    property bool quitting: false
    Keys.onPressed: function(event) { event.accepted = quitting }
    property bool launchUiVisible: true
    property bool spinnerReady: false
    property string disconnectHint: ""
    property string launchWarningText: ""
    readonly property string warningText: quitting ? "" : launchWarningText

    function finishLaunchPreflight(overlayOff) {
        if (!launchUiVisible || quitting || stackView.currentItem !== segue) return
        if (overlayOff) {
            const warning = qsTr("Steam Performance Overlay is off. VRR may not work because of Gamescope bugs. Set the overlay to level 1 or higher.")
            console.warn(warning)
            launchWarningText = launchWarningText ? launchWarningText + "\n\n" + warning : warning
        }
        startSessionTimer.interval = launchWarningText ? 3500 : 0
        startSessionTimer.start()
    }

    ConsoleBackdrop { anchors.fill: parent; artwork: segue.artwork }

    // The initial URL can be a placeholder while the library fetches the image.
    Connections {
        target: segue.artworkModel
        function onArtworkAvailable(appId, image) {
            if (appId === segue.appId) segue.artwork = image
        }
    }

    function stageStarting(stage)
    {
        // Update the spinner text
        stageText = qsTr("Starting %1...").arg(stage)
    }

    function stageFailed(stage, errorCode, failingPorts)
    {
        // Display the error dialog after Session::exec() returns
        streamSegueErrorDialog.text = qsTr("Starting %1 failed: Error %2").arg(stage).arg(errorCode)

        if (failingPorts) {
            streamSegueErrorDialog.text += "\n\n" + qsTr("Check your firewall and port forwarding rules for port(s): %1").arg(failingPorts)
        }
    }

    function connectionStarted()
    {
        startSessionTimer.stop()
        launchWarningText = ""

        // Hide the UI contents so the user doesn't
        // see them briefly when we pop off the StackView
        launchUiVisible = false

        // Hide the window now that streaming has begun
        window.visible = false
    }

    function displayLaunchError(text)
    {
        // Display the error dialog after Session::exec() returns
        streamSegueErrorDialog.text = text
        console.error(text)
    }

    function quitStarting()
    {
        // The session owns this quit and will emit sessionFinished once.
        quitting = true
        stageText = qsTr("Quitting %1...").arg(appName)
        launchUiVisible = true
        window.visible = true
    }

    function sessionFinished(portTestResult)
    {
        startSessionTimer.stop()
        launchWarningText = ""

        if (portTestResult !== 0 && portTestResult !== -1 && streamSegueErrorDialog.text) {
            streamSegueErrorDialog.text += "\n\n" + qsTr("This PC's Internet connection is blocking Moonlight. Streaming over the Internet may not work while connected to this network.")
        }

        // Re-enable GUI gamepad usage now
        SdlGamepadKeyNavigation.enable()

        // Pop the StreamSegue off the stack if this is a GUI-based app launch
        if (!quitAfter) {
            stackView.pop()
        }

        if (quitAfter && !streamSegueErrorDialog.text) {
            // If this was a CLI launch without errors, exit now
            Qt.quit()
        }
        else {
            // Show the Qt window again after streaming
            window.visible = true

            // Display any launch errors. We do this after
            // the Qt UI is visible again to prevent losing
            // focus on the dialog which would impact gamepad
            // users.
            if (streamSegueErrorDialog.text) {
                streamSegueErrorDialog.quitAfter = quitAfter
                streamSegueErrorDialog.open()
            }
        }
    }

    function sessionReadyForDeletion()
    {
        // Garbage collect the Session object since it's pretty heavyweight
        // and keeps other libraries (like SDL_TTF) around until it is deleted.
        session = null
        gc()
    }

    StackView.onDeactivating: {
        startSessionTimer.stop()
        launchWarningText = ""

        // Show the toolbar again when popped off the stack
        toolBar.visible = true

        // Re-enable GUI gamepad usage now
        SdlGamepadKeyNavigation.enable()
    }

    StackView.onActivated: {
        // Hide the toolbar before we start loading
        toolBar.visible = false

        // Hook up our signals
        session.stageStarting.connect(stageStarting)
        session.stageFailed.connect(stageFailed)
        session.connectionStarted.connect(connectionStarted)
        session.displayLaunchError.connect(displayLaunchError)
        session.steamPerformanceOverlayChecked.connect(finishLaunchPreflight)
        session.quitStarting.connect(quitStarting)
        session.sessionFinished.connect(sessionFinished)
        session.readyForDeletion.connect(sessionReadyForDeletion)

        // Ensure the SystemProperties async thread is finished,
        // since it may currently be using the SDL video subsystem
        SystemProperties.waitForAsyncLoad()

        // Kick off the stream
        spinnerTimer.start()
        session.dockVrrChecked.connect(function(recovered, waitingForNetwork) {
            if (recovered) {
                streamLoader.active = true
            } else {
                dockRecoveryDialog.waitingForNetwork = waitingForNetwork
                dockRecoveryDialog.open()
            }
        })
        if (session.recoverDockVrr(window)) {
            stageText = qsTr("Restoring dock VRR…")
        } else {
            streamLoader.active = true
        }
    }

    Dialog {
        id: dockRecoveryDialog
        anchors.centerIn: parent
        property bool waitingForNetwork: false
        title: waitingForNetwork ? qsTr("Dock Ethernet is unavailable") : qsTr("Dock VRR is unavailable")
        modal: true
        width: Math.min(segue.width * 0.88, Style.px(640, window))
        padding: Style.px(20, window)
        standardButtons: Dialog.Yes | Dialog.No

        background: Rectangle {
            radius: Style.px(14, window)
            color: Style.raised
            border.color: Style.warning
        }

        contentItem: Label {
            text: dockRecoveryDialog.waitingForNetwork ? qsTr("VRR is restored. Try streaming on the available network?") : qsTr("Start this stream at fixed refresh?")
            font.pixelSize: Style.typeSize("body", window)
            color: Style.text
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
        onAccepted: streamLoader.active = true
        onRejected: {
            sessionFinished(0)
            sessionReadyForDeletion()
        }
    }

    Timer {
        id: spinnerTimer

        // Display the spinner appearance a bit to allow us to reach
        // the code in Session.exec() that pumps the event loop.
        // If we display it immediately, it will briefly hang in the
        // middle of the animation on Windows, which looks very
        // obviously broken.
        interval: 100
        onTriggered: segue.spinnerReady = true
    }

    Timer {
        id: startSessionTimer
        onTriggered: {
            // Garbage collect QML stuff before we start streaming,
            // since we'll probably be streaming for a while and we
            // won't be able to GC during the stream.
            gc()

            // Run the streaming session to completion
            segue.launchWarningText = ""
            session.start()
        }
    }

    Loader {
        id: streamLoader
        active: false
        asynchronous: true

        onLoaded: {
            // Set the hint text. We do this here rather than
            // in the presentation itself to synchronize
            // with Session.exec() which requires no concurrent
            // gamepad usage.
            segue.disconnectHint = qsTr("Tip:") + " " + qsTr("Press %1 to disconnect your session").arg(SdlGamepadKeyNavigation.getConnectedGamepads() > 0 ?
                                                  qsTr("Start+Select+L1+R1") : qsTr("Ctrl+Alt+Shift+Q"))

            // Stop GUI gamepad usage now
            SdlGamepadKeyNavigation.disable()

            // Initialize the session and probe for host/client capabilities
            if (!session.initialize(window)) {
                sessionFinished(0);
                sessionReadyForDeletion();
                return;
            }

            const warnings = session.launchWarnings
            for (var i = 0; i < warnings.length; i++) {
                console.warn(warnings[i])
            }

            segue.launchWarningText = warnings.join("\n\n")
            if (!StreamingPreferences.steamPerformanceOverlayWarning ||
                    !session.checkSteamPerformanceOverlay(window)) {
                finishLaunchPreflight(false)
            }
        }

        sourceComponent: Item {}
    }

    GameActionView {
        anchors.fill: parent
        visible: segue.launchUiVisible
        appName: segue.appName
        warningText: segue.warningText
        artwork: segue.artwork
        status: segue.stageText || (segue.isResume ? qsTr("Resuming…") : qsTr("Starting…"))
        compactStatus: segue.stageText || (segue.isResume ? qsTr("Resuming %1...").arg(segue.appName) :
                                                           qsTr("Starting %1...").arg(segue.appName))
        disconnectHint: segue.quitting ? "" : segue.disconnectHint
        showSpinner: segue.spinnerReady
    }
}
