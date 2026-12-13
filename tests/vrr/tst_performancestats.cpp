#include "assertions.h"
#include "../../app/streaming/video/performancestats.h"
#include "../../app/streaming/video/ffmpeg-renderers/pacer/vrr/cadencedetection.h"
#include "../../app/streaming/video/ffmpeg-renderers/pacer/vrr/inputbuffer.h"
#include <iostream>

using namespace PerformanceStats;

int main(int argc, char** argv)
{
    const auto buffer = formatVrr(5700, 1250, 98.25, 999500);
    assert(buffer == "Adaptive buffer: 6.95 ms\nPacing score: 98.25% | Goal: 99.95%\n");
    assert(formatVrr(5700, 0, 0.0, 995000) ==
           "Adaptive buffer: 5.70 ms\nPacing score: 0.00% | Goal: 99.50%\n");
    assert(formatVrr(3000, 0, std::nullopt, 999500) ==
           "Adaptive buffer: 3.00 ms\nPacing score: collecting | Goal: 99.95%\n");
    assert(formatVrr(0, 0, std::nullopt, 0) ==
           "Adaptive buffer: 0.00 ms\nPacing score: collecting | Goal: N/A\n");

    CaptureLatencyStats capture;
    using Vrr13::PresentationTimeKind;
    const auto fallback = estimatePipelineLatency(capture, 1.8, 3, 7.04, 2.78, 4.55);
    assert(!estimatePipelineLatency(capture, 1.8, 0, 7.04, 2.78, 4.55));
    assert(!estimatePipelineLatency(capture, 0, 3, 7.04, 2.78, 4.55));
    assert(formatCaptureLatency(capture) == "Capture to display: N/A\n");
    assert(formatCaptureLatency(capture, fallback) == "Pipeline to handoff only: estimated mean 17.67 ms\n");
    capture.valid = true;
    capture.medianUs = 11300;
    capture.p95Us = 14200;
    capture.uncertaintyUs = 401;
    assert(formatCaptureLatency(capture, fallback) ==
           "Capture to submit only: median 11.3 | p95 14.2 ms (clock \xC2\xB1" "0.5 ms)\n");
    capture.displayKind = PresentationTimeKind::DisplayEvent;
    const auto display = formatCaptureLatency(capture, fallback);
    assert(display == "Capture to OS display: median 11.3 | p95 14.2 ms (clock \xC2\xB1" "0.5 ms)\n");
    capture.displayKind = PresentationTimeKind::DisplayEstimate;
    assert(formatCaptureLatency(capture, fallback) ==
           "Capture to display (est.): median 11.3 | p95 14.2 ms (clock \xC2\xB1" "0.5 ms)\n");
    capture.backend = VrrNativePresentationBackend::Vulkan;
    assert(formatCaptureLatency(capture).find("Gamescope est.") != std::string::npos);
    capture.backend = VrrNativePresentationBackend::SampleLayer;
    assert(formatCaptureLatency(capture).find("next refresh (est.)") != std::string::npos);
    capture.backend = VrrNativePresentationBackend::Dxgi;
    capture.displayed = 2;
    capture.eligible = 3;
    capture.displayWindow = {8155, 12001, 10900, 17660, true};
    assert(formatCaptureLatency(capture) ==
           "Capture to display (DXGI est.): median 11.3 | p95 14.2 ms\n");
    assert(formatCaptureLatency(capture, fallback, true) ==
           "Capture to display (DXGI est.): median 11.3 [8.1-12.1] | p95 14.2 [10.9-17.7] ms (2/3 matched)\n");
    capture.meanUs = 7000;
    capture.fromDecoderOutput = true;
    const auto local = estimatePipelineLatency(capture, 1.8, 3, 7.04, 2.78, 4.55);
    assert(formatCaptureLatency(capture, local) == "Pipeline to display (DXGI est.): estimated mean 20.12 ms\n");
    assert(formatCaptureLatency(capture) == "Capture to display: N/A\n");
    if (argc > 1 && std::string(argv[1]) == "--fixture") {
        std::cout << buffer << display;
        return 0;
    }

    // Host timestamp jitter is not a display error. Frames submitted and shown
    // exactly on plan while source timestamps alternate by 0.8 ms: the old
    // source-relative display line flagged every interval.
    for (const bool displayAdded : {false, true}) {
        Vrr13::CadenceDetection sourceRelative;
        Vrr13::PresentTiming present;
        const Vrr13::PresentTiming::Limits limits{500, 8333, 9091, 0};
        for (uint64_t i = 1; i <= 200; ++i) {
            const uint64_t plan = 1000000 + i * 9091;
            const uint64_t source = plan + (i % 2 ? 800 : 0);
            const uint64_t shown = plan + 4800 + (displayAdded && i == 100 ? 600 : 0);
            sourceRelative.observe({i, source, shown, shown + 1000, 0, true}, 500);
            present.observe({i, plan - 200, shown, plan, 0, shown + 1000}, limits);
        }
        assert(sourceRelative.stats().deviations == sourceRelative.stats().intervals);
        assert(present.stats().intervals == 199);
        // Display-added error beyond tolerance still counts, on both sides.
        assert(present.stats().misses == (displayAdded ? 2u : 0u));
    }

    // Exact 500 us is accepted; only strictly larger certain residuals count.
    for (uint64_t error : {499, 500, 501}) {
        Vrr13::CadenceDetection cadence;
        cadence.observe({1, 10000, 1000000, 1100000, 0, true}, 500);
        cadence.observe({2, 20000, 1010000 + error, 1200000, 0, true}, 500);
        assert(cadence.stats().intervals == 1);
        assert(cadence.stats().deviations == (error > 500 ? 1 : 0));
        assert(cadence.stats().uncertain == 0);
    }
    // A qualified input hitch crosses B+T strictly; recovery credit does not
    // erase an interval hitch that was actually observed.
    for (uint64_t room : {0, 760}) for (uint64_t error : {499, 500, 501}) {
        Vrr13::InputGoalBuffer input;
        input.reset(5000);
        input.setGoalSolver(120000000, 700);
        input.observe(1, 1000000, 1000000, int64_t(5000 + error), true,
            0, 20000, 999500, 300000000, 4000, 1000, 0, 500, room, 0, error > 500);
        assert(input.stats().targetUs == 5000); // One observation is not a qualified pair.
        assert(input.stats().recentMissed == (error > 500 ? 1 : 0));
    }
    Vrr13::CadenceDetection cadence;
    cadence.observe({1, 10000, 1000000, 1100000, 1, true}, 500);
    cadence.observe({2, 20000, 1010501, 1200000, 1, true}, 500);
    assert(cadence.stats().deviations == 0 && cadence.stats().uncertain == 1);
    // Missing identity breaks adjacency and contributes no fake clean pair.
    cadence.observe({4, 40000, 1030000, 1300000, 0, true}, 500);
    assert(cadence.stats().intervals == 1);
    cadence.observe({5, 50000, 1040000, 1400000, 0, true}, 500);
    assert(cadence.stats().intervals == 2);
    // Rolling 2 s buckets expire old errors and their denominator together.
    cadence.observe({6, 60000, 1050000, 3500000, 0, true}, 500);
    assert(cadence.stats().intervals == 1 && cadence.stats().deviations == 0);
    std::cout << "Latency overlay, plan-referenced present timing, strict tolerance and matched-window denominator passed\n";
}
