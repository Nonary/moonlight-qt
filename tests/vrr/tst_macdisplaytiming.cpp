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
    return 0;
}
