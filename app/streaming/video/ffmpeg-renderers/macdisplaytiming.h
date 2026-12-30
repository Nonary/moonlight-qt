#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cmath>
#include <cstdint>
#include "ivrrframepresenter.h"

struct SDL_Window;

// NSScreen reports the actual supported presentation range. SDL's current
// display mode can report zero Hz for ProMotion, so it is not a reliable
// adaptive-display maximum on macOS.
struct MacDisplayTiming {
    int maximumFramesPerSecond = 0;
    double minimumRefreshInterval = 0;
    double maximumRefreshInterval = 0;
    double displayUpdateGranularity = 0;
    unsigned int displayId = 0;
    bool nativeFullscreen = false;
    bool externalDisplay = false;

    bool hasValidTiming() const
    {
        return maximumFramesPerSecond > 0 &&
            std::isfinite(minimumRefreshInterval) && minimumRefreshInterval > 0 &&
            std::isfinite(maximumRefreshInterval) &&
            maximumRefreshInterval >= minimumRefreshInterval &&
            std::isfinite(displayUpdateGranularity) && displayUpdateGranularity >= 0;
    }

    bool supportsVariableRefresh() const
    {
        // Both continuous Adaptive-Sync and discrete ProMotion ranges qualify.
        // Fixed-refresh screens report equal minimum and maximum intervals.
        return hasValidTiming() &&
            maximumRefreshInterval - minimumRefreshInterval > 0.000001;
    }

    bool supportsExternalVariableRefresh() const
    {
        return displayId != 0 && externalDisplay && supportsVariableRefresh();
    }

    bool supportsExternalVariableRefreshRate(int fps) const
    {
        if (fps <= 0 || !supportsExternalVariableRefresh()) {
            return false;
        }
        const double interval = 1.0 / fps;
        return interval >= minimumRefreshInterval && interval <= maximumRefreshInterval;
    }

    bool matchesExternalVariableRefresh(const MacDisplayTiming& target) const
    {
        return supportsExternalVariableRefresh() && target.supportsExternalVariableRefresh() &&
            displayId == target.displayId && maximumFramesPerSecond == target.maximumFramesPerSecond &&
            std::abs(minimumRefreshInterval - target.minimumRefreshInterval) <= 1e-9 &&
            std::abs(maximumRefreshInterval - target.maximumRefreshInterval) <= 1e-9 &&
            std::abs(displayUpdateGranularity - target.displayUpdateGranularity) <= 1e-9;
    }
};

// Query on the main thread, where the SDL Cocoa window and NSScreen live.
// Returns an empty result on macOS before 12 or when the window has no screen.
MacDisplayTiming queryMacDisplayTiming(SDL_Window* window);

// Resolve the SDL display's desktop bounds against CoreGraphics display IDs,
// then query its NSScreen. This avoids assuming SDL and NSScreen enumerate
// displays in the same order. Also main-thread only.
MacDisplayTiming queryMacDisplayTimingForDisplay(int displayIndex);

// CAMetalDisplayLink supplies both a render deadline and a predicted display
// time on the Core Animation clock. Only the latter is a display candidate.
// Suppress a missed deadline instead of claiming the drawable made it.
inline uint64_t metalDisplayTargetUs(double deadline, double presentation, double reference,
                                     uint64_t beforeUs, uint64_t afterUs)
{
    if (!std::isfinite(deadline) || !std::isfinite(presentation) || !std::isfinite(reference) ||
            reference <= 0 || deadline <= reference || presentation < deadline ||
            presentation - reference > 0.100 || !beforeUs || afterUs < beforeUs ||
            afterUs - beforeUs > 500 || afterUs > UINT64_MAX - 100000) return 0;
    const auto midpoint = beforeUs + (afterUs - beforeUs) / 2;
    const auto finish = midpoint + uint64_t((deadline - reference) * 1e6 + 0.5);
    return finish > afterUs ? midpoint + uint64_t((presentation - reference) * 1e6 + 0.5) : 0;
}

// Match a renderer's displayed image by identity without retaining decoder
// surfaces. An observation brackets a change at the layer, not panel scanout.
class SampleLayerTiming {
public:
    void observe(VrrPresentFeedback& feedback, uintptr_t pixel, uint64_t beforeUs, uint64_t afterUs)
    {
        if (!pixel || !beforeUs || afterUs < beforeUs || afterUs - beforeUs > 500) return;
        const Entry* match = nullptr;
        for (const auto& entry : m_Recent) {
            if (entry.pixel == pixel && entry.submitUs <= beforeUs && beforeUs - entry.submitUs <= MaxAgeUs) {
                if (match) return; // Ambiguous buffer reuse.
                match = &entry;
            }
        }
        if (!match || match->id < m_LastId) return;
        if (match->id != m_LastId && m_LastId && pixel != m_LastPixel &&
                beforeUs > m_LastSeenUs && beforeUs - m_LastSeenUs <= MaxAgeUs) {
            feedback.latchSampleValid = true;
            feedback.latchSubmissionId = match->id;
            feedback.latchTimeKind = Vrr13::PresentationTimeKind::DisplayEstimate;
            feedback.captureLayerEarliestUs = (std::max)(match->submitUs, m_LastSeenUs);
            feedback.latchTimeUs = afterUs;
        }
        m_LastPixel = pixel;
        m_LastSeenUs = beforeUs;
        m_LastId = match->id;
    }

    void enqueued(VrrPresentFeedback& feedback, uintptr_t pixel, uint64_t outputTicks, uint64_t nowTicks,
                  double ticksPerSecond, uint64_t beforeUs, uint64_t afterUs)
    {
        const auto submit = feedback.submissionTimeUs;
        if (!submit || !feedback.submissionId) return;
        // A newly enqueued buffer supersedes the previous use of that storage.
        for (auto& entry : m_Recent) {
            if (entry.pixel == pixel) entry = {};
        }
        m_Recent[m_Next++ % m_Recent.size()] = {pixel, feedback.submissionId, submit};
        if (beforeUs < submit || afterUs < beforeUs || afterUs - beforeUs > 500 ||
                !nowTicks || outputTicks <= nowTicks || !std::isfinite(ticksPerSecond) ||
                ticksPerSecond <= 0) return;
        const double delayUs = double(outputTicks - nowTicks) * 1000000.0 / ticksPerSecond;
        if (delayUs > MaxAgeUs || afterUs > UINT64_MAX - MaxAgeUs) return;
        const auto target = beforeUs + (afterUs - beforeUs) / 2 + uint64_t(delayUs + 0.5);
        if (target > afterUs && target - submit <= MaxAgeUs) feedback.captureNextRefreshUs = target;
    }

private:
    static constexpr uint64_t MaxAgeUs = 100000;
    struct Entry { uintptr_t pixel; uint64_t id, submitUs; };
    std::array<Entry, 16> m_Recent{};
    size_t m_Next = 0;
    uintptr_t m_LastPixel = 0;
    uint64_t m_LastId = 0, m_LastSeenUs = 0;
};
