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
    // CVDisplayLink predicts a future refresh, not completion. Only the
    // latest enqueue before it remains a candidate, including with V-Sync off.
    SampleLayerTiming timing;
    auto enqueue = [&](uint64_t id, uint64_t submit, uint64_t target, double hz = 24000000,
                       uint64_t bracket = 4) {
        VrrPresentFeedback result;
        result.submissionId = id;
        result.submissionTimeUs = submit;
        timing.enqueued(result, target, 1000000, hz, submit + 100, submit + 100 + bracket);
        return result;
    };
    assert(!enqueue(1, 10000, 1240000).latchSampleValid);
    assert(!enqueue(2, 15000, 1120000).latchSampleValid);
    const auto matched = enqueue(3, 21000, 0);
    assert(matched.latchSampleValid && matched.latchSubmissionId == 2);
    assert(matched.latchTimeKind == Vrr13::PresentationTimeKind::DisplayEstimate);
    assert(matched.latchTimeUs == 20102 && matched.presentationUncertaintyUs == 3);
    assert(!enqueue(4, 22000, 999999).latchSampleValid); // Already behind the enqueue.
    assert(!enqueue(5, 33000, 1240000, 0).latchSampleValid);
    assert(!enqueue(6, 44000, 1240000, 24000000, 501).latchSampleValid);
    assert(!enqueue(7, 55000, 1240000).latchSampleValid);
    assert(!enqueue(8, 200000, 0).latchSampleValid); // Stale.
    return 0;
}
