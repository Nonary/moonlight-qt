pragma Singleton
import QtQuick 2.9
QtObject {
    enum Quality { Minimum, Recommended, Moderate, Maximum }
    property bool running: false
    property bool bandwidthReady: false
    property int bandwidthKbps: 0
    property string bandwidthQuality: "target"
    property int bandwidthTargetKbps: 0
    property int paceMbps: 0
    property string linkSummary: ""
    property string message: ""
    property var results: []
    property string requestedHost
    property int requestedTarget: -1
    property int requestedFps
    property int displayWidth
    property int displayHeight
    property int decoderStarts: 0
    signal changed()
    function reset() {
        running = false
        bandwidthReady = false
        results = []
        message = ""
        changed()
    }
    function cancel() {
        // A stopped decoder may leave completed formats in the service.
        running = false
        bandwidthReady = false
        message = "Test stopped. Test bandwidth again to continue."
        changed()
    }
    function start(manager, uuid, fps, width, height, target) {
        reset()
        requestedHost = uuid
        requestedFps = fps
        requestedTarget = target
        displayWidth = width
        displayHeight = height
        running = true
        changed()
    }
    function finishBandwidth(success) {
        bandwidthKbps = success ? 600000 : 0
        bandwidthTargetKbps = 425000
        paceMbps = success ? 750 : 0
        message = success ? "Target met." : "No authenticated UDP packets received."
        running = false
        bandwidthReady = success
        changed()
    }
    function startDecoderTest(uuid, target) {
        if (!bandwidthReady || uuid !== requestedHost || target !== requestedTarget) return
        decoderStarts++
        results = []
        running = true
        bandwidthReady = false
        changed()
    }
    function reportDecoderSamples() {
        results = [
            {width: 3840, height: 2160, chroma444: true, hdr: true, valid: false, error: "Frame allocation failed"},
            {width: 1920, height: 1080, chroma444: false, hdr: false, valid: true, keepsUp: true,
             bitrateKbps: 312501, frameMs: 3.8, loadPercent: 23, guideKbps: 250000, imageKbps: 250000,
             qualityDb: 35.2, tier: "any", quality: "full"}
        ]
        changed()
    }
    function finishDecoder() {
        reportDecoderSamples()
        message = "Stress test complete. Select a format and choose Apply format."
        running = false
        bandwidthReady = true
        changed()
    }
}
