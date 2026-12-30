#include "../../app/streaming/video/ffmpeg-renderers/macdisplaytiming.h"

#include "assertions.h"
#include <limits>

int main()
{
    const MacDisplayTiming adaptive{120, 1.0 / 120, 1.0 / 48, 0, 42, false, true};
    assert(adaptive.hasValidTiming());
    assert(adaptive.supportsVariableRefresh());
    assert(adaptive.supportsExternalVariableRefreshRate(116));
    assert(!adaptive.supportsExternalVariableRefreshRate(121));
    assert(!adaptive.supportsExternalVariableRefreshRate(47));

    auto fullscreen = adaptive;
    fullscreen.nativeFullscreen = true;
    assert(fullscreen.matchesExternalVariableRefresh(adaptive));
    fullscreen.displayId = 43;
    assert(!fullscreen.matchesExternalVariableRefresh(adaptive));
    fullscreen.displayId = adaptive.displayId;
    fullscreen.maximumRefreshInterval = 1.0 / 60;
    assert(!fullscreen.matchesExternalVariableRefresh(adaptive));
    fullscreen.displayId = 0;
    assert(!fullscreen.supportsExternalVariableRefresh());

    // ProMotion may describe discrete supported rates rather than continuous
    // Adaptive-Sync. Its changing interval still qualifies for Metal pacing.
    const MacDisplayTiming promotion{120, 1.0 / 120, 1.0 / 24, 1.0 / 120, 43, true, false};
    assert(promotion.supportsVariableRefresh());
    assert(!promotion.supportsExternalVariableRefreshRate(116));

    const MacDisplayTiming fixed{120, 1.0 / 120, 1.0 / 120, 1.0 / 120, 44, true, true};
    assert(fixed.hasValidTiming());
    assert(!fixed.supportsVariableRefresh());
    assert(!fixed.supportsExternalVariableRefreshRate(116));
    assert(!MacDisplayTiming{}.hasValidTiming());
    assert((!MacDisplayTiming{120, 0, 1.0 / 48, 0}.hasValidTiming()));
    assert((!MacDisplayTiming{120, 1.0 / 48, 1.0 / 120, 0}.hasValidTiming()));
    assert((!MacDisplayTiming{120, 1.0 / 120, 1.0 / 48, -1}.hasValidTiming()));
    assert((!MacDisplayTiming{0, 1.0 / 120, 1.0 / 48, 0}.hasValidTiming()));
    assert((!MacDisplayTiming{120, std::numeric_limits<double>::quiet_NaN(),
                            1.0 / 48, 0}.hasValidTiming()));
    assert((!MacDisplayTiming{120, 1.0 / 120,
                            std::numeric_limits<double>::infinity(), 0}.hasValidTiming()));
    // The presentation target can be well after the drawable deadline.
    assert(metalDisplayTargetUs(22.002, 22.010, 22.0, 70000, 70004) == 80002);
    assert(metalDisplayTargetUs(22.005, 22.005, 22.0, 70000, 70004) == 75002);
    assert(!metalDisplayTargetUs(21.999, 22.010, 22.0, 70000, 70004));
    assert(!metalDisplayTargetUs(22.002, 22.001, 22.0, 70000, 70004));
    assert(!metalDisplayTargetUs(22.002, 22.010, 22.0, 70000, 70501));
    assert(!metalDisplayTargetUs(22.002, 22.101, 22.0, 70000, 70004));
    assert(!metalDisplayTargetUs(22.002, std::numeric_limits<double>::quiet_NaN(), 22.0, 70000, 70004));

    // Repeated observations of one pixel must move the lower bound when
    // AVFoundation still holds the preceding image across another refresh.
    SampleLayerTiming timing;
    auto enqueue = [&](uint64_t id, uint64_t submit, uint64_t target, double hz = 24000000,
                       uint64_t bracket = 4) {
        VrrPresentFeedback result;
        result.submissionId = id;
        result.submissionTimeUs = submit;
        timing.enqueued(result, id, target, 1000000, hz, submit + 100, submit + 100 + bracket);
        return result;
    };
    auto read = [&](uintptr_t pixel, uint64_t time, uint64_t bracket = 4) {
        VrrPresentFeedback result;
        timing.observe(result, pixel, time, time + bracket);
        return result;
    };
    assert(enqueue(1, 10000, 1240000).captureNextRefreshUs == 20102);
    assert(!read(1, 21000).latchSampleValid);
    assert(enqueue(2, 22000, 1120000).captureNextRefreshUs == 27102);
    assert(!read(1, 31000).latchSampleValid);
    assert(!read(42, 31500).latchSampleValid);
    assert(!read(2, 32000, 501).latchSampleValid);
    const auto matched = read(2, 39000);
    assert(matched.latchSampleValid && matched.latchSubmissionId == 2);
    assert(matched.latchTimeKind == Vrr13::PresentationTimeKind::DisplayEstimate);
    assert(matched.captureLayerEarliestUs == 31000 && matched.latchTimeUs == 39004);
    assert(!read(2, 40000).latchSampleValid);
    assert(!read(1, 41000).latchSampleValid);
    assert(!enqueue(3, 42000, 999999).captureNextRefreshUs);
    assert(!enqueue(4, 43000, 1240000, 0).captureNextRefreshUs);
    assert(!enqueue(5, 44000, 1240000, 24000000, 501).captureNextRefreshUs);
    assert(!read(5, 200000).latchSampleValid);
    return 0;
}
