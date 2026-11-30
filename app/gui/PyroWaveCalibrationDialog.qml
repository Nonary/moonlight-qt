import QtQuick 2.12
import QtQuick.Controls 2.5
import QtQuick.Layouts 1.3
import QtQuick.Window 2.2
import ComputerManager 1.0
import ComputerModel 1.0
import PyroWaveCalibrator 1.0
import StreamingPreferences 1.0
import SystemProperties 1.0
import "ConsoleStyle.js" as Style

NavigableDialog {
    id: dialog
    objectName: "pyrowaveCalibrationDialog"
    parent: Overlay.overlay
    title: qsTr("Calibrate PyroWave")
    width: Math.min(Style.px(780, hostWindow), parent.width - Style.px(32, hostWindow))
    height: Math.min(Style.px(decoder ? 670 : 440, hostWindow), parent.height - Style.px(32, hostWindow))
    focus: true
    signal applyFormat(var option, int paceMbps)

    property bool decoder: false
    property bool stopping: false
    property int fps
    property int testedTarget: -1
    property string testedUuid: ""
    property bool hostLost: false
    readonly property bool running: PyroWaveCalibrator.running
    readonly property bool matches: !hostLost && testedUuid !== "" && testedUuid === selection.selectedUuid && testedTarget === targetValue
    readonly property bool verified: matches && PyroWaveCalibrator.bandwidthReady
    readonly property var samples: decoder && matches ? PyroWaveCalibrator.results : []
    readonly property var choice: formats.currentIndex >= 0 && formats.currentIndex < samples.length ? samples[formats.currentIndex] : null
    readonly property bool applicable: verified && !running && !!choice && choice.valid && (!choice.hdr || SystemProperties.supportsHdr)
    readonly property var targets: [PyroWaveCalibrator.Minimum, PyroWaveCalibrator.Recommended, PyroWaveCalibrator.Moderate, PyroWaveCalibrator.Maximum]
    readonly property int targetValue: targets[target.currentIndex]
    readonly property var descriptions: [
        qsTr("Use half the recommended image bitrate."),
        qsTr("Test the codec developer’s recommended image bitrate for each format."),
        qsTr("Aim for 60% of link speed, with the recommended bitrate as a floor when the connection allows."),
        qsTr("Find the highest bitrate the connection and decoder sustain with network headroom.")
    ]

    ComputerModel {
        id: computers
        Component.onCompleted: initialize(ComputerManager)
    }
    CalibrationHostSelection {
        id: selection
        hosts: computers.calibrationHosts
        testedUuid: dialog.testedUuid
        onTestedHostUnavailable: {
            dialog.hostLost = true
            if (dialog.running) dialog.stop()
        }
    }

    function stop() {
        stopping = true
        PyroWaveCalibrator.cancel()
    }
    function testConnection() {
        if (running || !selection.selectedUuid) return
        hostLost = false
        stopping = false
        testedUuid = selection.selectedUuid
        testedTarget = targetValue
        PyroWaveCalibrator.start(ComputerManager, testedUuid, fps,
                                 Math.round(Screen.width * Screen.devicePixelRatio),
                                 Math.round(Screen.height * Screen.devicePixelRatio), testedTarget)
    }
    function testDecoder() {
        if (!verified || running) return
        decoder = true
        stopping = false
        formats.currentIndex = -1
        PyroWaveCalibrator.startDecoderTest(testedUuid, testedTarget)
        run.forceActiveFocus()
    }
    function formatName(option) {
        return qsTr("%1p · %2 · %3").arg(option.height).arg(option.chroma444 ? "4:4:4" : "4:2:0").arg(option.hdr ? "HDR" : "SDR")
    }
    function rating(option) {
        if (!option.valid) return option.error
        if (option.hdr && !SystemProperties.supportsHdr) return qsTr("No HDR display")
        if (!option.keepsUp) return qsTr("Decoder too slow")
        if (option.tier === "vrrLarge") return qsTr("Needs Smooth VRR")
        if (option.tier === "vrr") return qsTr("Needs VRR")
        return qsTr("Any display")
    }
    function measurementDetails(option) {
        var lines = [PyroWaveCalibrator.linkSummary]
        if (option && option.valid) {
            lines.push(qsTr("%1 Mbps of image data, against a recommended %2 Mbps. The applied rate includes FEC and packet overhead.")
                       .arg(option.imageKbps / 1000).arg(option.guideKbps / 1000))
            lines.push(qsTr("99% of frames decoded and drew within %1 ms, or %2% of the frame interval.")
                       .arg(option.frameMs.toFixed(1)).arg(option.loadPercent))
            if (option.deviceLimited) lines.push(qsTr("The decoder limited the tested bitrate."))
            if (option.linkLimited) lines.push(qsTr("The connection limited the tested bitrate."))
        }
        return lines.join("\n\n")
    }
    function preferredFormat() {
        var first = -1
        for (var i = 0; i < samples.length; ++i) {
            var option = samples[i]
            if (!option.valid || !option.keepsUp || (option.hdr && !SystemProperties.supportsHdr)) continue
            if (option.width === StreamingPreferences.width && option.height === StreamingPreferences.height &&
                    option.chroma444 === StreamingPreferences.enableYUV444 && option.hdr === StreamingPreferences.enableHdr) return i
            if (first < 0) first = i
        }
        return first
    }
    onRunningChanged: {
        if (!opened || running) return
        Qt.callLater(function() {
            if (!opened || running) return
            if (decoder && verified && formats.count) {
                formats.currentIndex = preferredFormat()
                formats.forceActiveFocus()
            }
            else if (!decoder && verified) next.forceActiveFocus()
            else if (run.enabled) run.forceActiveFocus()
            else back.forceActiveFocus()
        })
    }
    onAboutToShow: {
        PyroWaveCalibrator.reset()
        decoder = false
        testedUuid = ""
        selection.reset(StreamingPreferences.uiLastHostUuid)
        testedTarget = -1
        hostLost = false
        stopping = false
        fps = StreamingPreferences.fps
        target.currentIndex = 1
    }
    onOpened: (selection.hasDefault ? run : host.enabled ? host : back).forceActiveFocus()
    onAboutToHide: { details.close(); PyroWaveCalibrator.reset() }

    contentItem: ColumnLayout {
        spacing: Style.px(12, dialog.hostWindow)
        ConsoleText {
            Layout.fillWidth: true
            role: "secondary"
            text: dialog.decoder ? qsTr("2 of 2 · Decoder at %1 FPS").arg(dialog.fps) : qsTr("1 of 2 · Connection at %1 FPS").arg(dialog.fps)
        }
        ScrollView {
            id: connection
            visible: !dialog.decoder
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            contentWidth: availableWidth
            contentHeight: form.height
            Column {
                id: form
                width: connection.availableWidth
                spacing: Style.px(10, dialog.hostWindow)
                ConsoleText { text: qsTr("Host") }
                AutoResizingComboBox {
                    id: host
                    objectName: "pyrowaveCalibrationHost"
                    width: parent.width
                    background: Rectangle {
                        color: Style.control
                        radius: Style.px(6, dialog.hostWindow)
                        ConsoleFocus { focused: host.activeFocus; radius: parent.radius }
                    }
                    model: selection.hosts.map(function(entry) { return entry.name })
                    Binding on currentIndex { value: selection.currentIndex }
                    onActivated: function(index) { selection.select(index) }
                    enabled: count > 0 && !dialog.running
                    displayText: count ? currentText : qsTr("No eligible hosts")
                    Accessible.name: qsTr("Host")
                    KeyNavigation.tab: target
                    KeyNavigation.backtab: back
                }
                ConsoleText { text: qsTr("Quality target") }
                AutoResizingComboBox {
                    id: target
                    objectName: "pyrowaveCalibrationTarget"
                    width: parent.width
                    background: Rectangle {
                        color: Style.control
                        radius: Style.px(6, dialog.hostWindow)
                        ConsoleFocus { focused: target.activeFocus; radius: parent.radius }
                    }
                    model: [qsTr("Minimum"), qsTr("Recommended"), qsTr("Moderate"), qsTr("Maximum")]
                    currentIndex: 1
                    enabled: !dialog.running
                    Accessible.name: qsTr("Quality target")
                    KeyNavigation.tab: run.enabled ? run : back
                    KeyNavigation.backtab: host.enabled ? host : back
                }
                ConsoleText {
                    width: parent.width
                    role: "secondary"
                    wrapMode: Text.Wrap
                    text: dialog.descriptions[target.currentIndex] || ""
                }
            }
        }
        ConsoleText {
            objectName: "pyrowaveCalibrationStatus"
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: dialog.hostLost ? Style.warning : Style.text
            text: dialog.hostLost ? qsTr("The tested host is no longer available. Test the connection again.") :
                  !host.count && computers.hostsMissingCalibrationProtocol.length ?
                      qsTr("PyroWave streaming is available on %1. To calibrate, use a host version that supports UDP bandwidth testing.")
                         .arg(computers.hostsMissingCalibrationProtocol.join(", ")) :
                  !host.count ? qsTr("Waiting for an online, paired, idle host with PyroWave calibration support.") :
                  !dialog.testedUuid ? qsTr("Test bandwidth to measure how much video this connection can carry.") :
                  !dialog.matches ? qsTr("Selection changed. Test bandwidth again to continue.") : PyroWaveCalibrator.message
        }
        ConsoleText {
            Layout.fillWidth: true
            visible: !dialog.decoder && dialog.verified
            wrapMode: Text.Wrap
            role: "secondary"
            text: qsTr("Measured %1 Mbps · Target %2 Mbps including overhead")
                .arg(PyroWaveCalibrator.bandwidthKbps / 1000).arg(PyroWaveCalibrator.bandwidthTargetKbps / 1000)
        }
        ProgressBar {
            Layout.fillWidth: true
            visible: dialog.running
            indeterminate: !dialog.decoder
            from: 0
            to: Qt.platform.os === "linux" ? 20 : 16
            value: dialog.samples.length
        }
        ListView {
            id: formats
            objectName: "pyrowaveCalibrationResults"
            visible: dialog.decoder
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: dialog.samples
            currentIndex: -1
            spacing: Style.px(2, dialog.hostWindow)
            highlightMoveDuration: 0
            onCurrentIndexChanged: if (currentIndex >= 0 && !dialog.running) positionViewAtIndex(currentIndex, ListView.Contain)
            keyNavigationEnabled: false
            enabled: count > 0 && !dialog.running
            activeFocusOnTab: true
            ScrollBar.vertical: ScrollBar {}
            function move(delta) {
                var index = currentIndex + delta
                if (index < 0) back.forceActiveFocus()
                else if (index >= count) (apply.enabled ? apply : run.enabled ? run : back).forceActiveFocus()
                else currentIndex = index
            }
            Keys.onUpPressed: move(-1)
            Keys.onDownPressed: move(1)
            Keys.onBacktabPressed: move(-1)
            Keys.onTabPressed: function(event) { move(event.modifiers & Qt.ShiftModifier ? -1 : 1) }
            Keys.onRightPressed: (apply.enabled ? apply : run.enabled ? run : back).forceActiveFocus()
            Keys.onReturnPressed: if (apply.enabled) apply.forceActiveFocus()
            Keys.onSpacePressed: if (apply.enabled) apply.forceActiveFocus()
            // ListView focuses the current delegate. Keep keyboard and controller
            // events on the row so the pointer button cannot consume confirm.
            delegate: Item {
                id: resultRow
                width: formats.width
                height: Style.px(54, dialog.hostWindow)

                ConsoleButton {
                    anchors.fill: parent
                    activeFocusOnTab: false
                    focusPolicy: Qt.NoFocus
                    enabled: !dialog.running
                    text: dialog.formatName(modelData)
                    selected: resultRow.ListView.isCurrentItem
                    Accessible.description: resultText.text
                    onClicked: { formats.currentIndex = index; formats.forceActiveFocus() }
                    contentItem: RowLayout {
                        ConsoleText { Layout.fillWidth: true; text: dialog.formatName(modelData); elide: Text.ElideRight }
                        ConsoleText {
                            id: resultText
                            Layout.maximumWidth: formats.width * 0.55
                            role: "secondary"
                            elide: Text.ElideRight
                            text: modelData.valid ? qsTr("%1 Mbps · %2").arg(modelData.bitrateKbps / 1000).arg(dialog.rating(modelData)) : dialog.rating(modelData)
                        }
                    }
                    ConsoleFocus { focused: formats.activeFocus && resultRow.ListView.isCurrentItem }
                }
            }
        }
        ConsoleText {
            Layout.fillWidth: true
            visible: dialog.decoder && !!dialog.choice && !dialog.running
            wrapMode: Text.Wrap
            role: "secondary"
            text: !dialog.choice ? "" : !dialog.choice.valid ? dialog.choice.error :
                  qsTr("%1 · %2 Mbps · %3 ms at the 99th percentile · %4")
                    .arg(dialog.formatName(dialog.choice)).arg(dialog.choice.bitrateKbps / 1000)
                    .arg(dialog.choice.frameMs.toFixed(1)).arg(dialog.choice.quality === "full" ? qsTr("Full quality") :
                        dialog.choice.quality === "reduced" ? qsTr("Reduced quality") : qsTr("Low quality"))
        }
    }

    NavigableDialog {
        id: details
        objectName: "pyrowaveMeasurementDetails"
        focus: true
        title: qsTr("Measurement details")
        parent: dialog.parent
        hostWindow: dialog.hostWindow
        width: dialog.width
        height: Math.min(dialog.height, Style.px(510, dialog.hostWindow))
        standardButtons: Dialog.Close
        contentItem: ScrollView {
            id: detailScroll
            clip: true
            contentWidth: availableWidth
            ConsoleText { width: detailScroll.availableWidth; text: dialog.measurementDetails(dialog.choice); wrapMode: Text.Wrap }
        }
        onClosed: if (dialog.opened && detailsButton.visible) Qt.callLater(function() { detailsButton.forceActiveFocus() })
    }

    footer: Pane {
        leftPadding: dialog.leftPadding
        rightPadding: dialog.rightPadding
        topPadding: 0
        bottomPadding: Style.px(24, dialog.hostWindow)
        background: Item {}
        contentItem: RowLayout {
            spacing: Style.px(8, dialog.hostWindow)
            ConsoleButton {
                id: back
                objectName: "pyrowaveCalibrationBack"
                text: dialog.decoder && !dialog.running ? qsTr("Back") : qsTr("Cancel")
                onClicked: {
                    if (!dialog.decoder || dialog.running) dialog.close()
                    else { dialog.decoder = false; target.forceActiveFocus() }
                }
                KeyNavigation.tab: dialog.decoder ? (formats.count && !dialog.running ? formats : run) : (host.enabled ? host : target.enabled ? target : run)
                KeyNavigation.right: detailsButton.visible ? detailsButton : run.enabled ? run : next
            }
            ConsoleButton {
                id: detailsButton
                objectName: "pyrowaveCalibrationDetails"
                visible: dialog.decoder && dialog.verified
                text: qsTr("Details")
                onClicked: details.open()
                KeyNavigation.tab: run
                KeyNavigation.right: run
                KeyNavigation.left: back
            }
            Item { Layout.fillWidth: true }
            ConsoleButton {
                id: run
                objectName: "pyrowaveCalibrationRun"
                text: dialog.running ? (dialog.stopping ? qsTr("Stopping…") : qsTr("Stop test")) :
                      dialog.decoder ? qsTr("Retest decoder") : qsTr("Test bandwidth")
                enabled: dialog.running ? !dialog.stopping : dialog.decoder ? dialog.verified : !!selection.selectedUuid
                onClicked: {
                    if (dialog.running) dialog.stop()
                    else if (dialog.decoder) dialog.testDecoder()
                    else dialog.testConnection()
                }
                KeyNavigation.tab: next.visible && next.enabled ? next : apply.enabled && apply.visible ? apply : back
                KeyNavigation.right: next.visible && next.enabled ? next : apply.visible && apply.enabled ? apply : back
                KeyNavigation.left: back
            }
            ConsoleButton {
                id: next
                objectName: "pyrowaveCalibrationNext"
                visible: !dialog.decoder
                enabled: dialog.verified
                primary: enabled
                text: qsTr("Test decoder")
                onClicked: dialog.testDecoder()
                KeyNavigation.tab: back
                KeyNavigation.left: run
            }
            ConsoleButton {
                id: apply
                objectName: "pyrowaveCalibrationApply"
                visible: dialog.decoder
                enabled: dialog.applicable
                primary: enabled
                text: dialog.choice && dialog.choice.valid && !dialog.choice.keepsUp ? qsTr("Use anyway") : qsTr("Apply format")
                onClicked: {
                    if (!dialog.applicable) return
                    dialog.applyFormat(dialog.choice, PyroWaveCalibrator.paceMbps)
                    dialog.close()
                }
                KeyNavigation.left: run
                KeyNavigation.tab: back
            }
        }
    }
}
