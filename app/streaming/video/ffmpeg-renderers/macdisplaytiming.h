#pragma once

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

// AVSampleBufferDisplayLayer exposes no flip time on enqueue. Use the next
// CVDisplayLink output target observed on the same screen. Multiple enqueues
// for that target leave only the newest candidate. No prediction is a receipt.
class SampleLayerTiming {
public:
    void enqueued(VrrPresentFeedback& feedback, uint64_t outputTicks, uint64_t nowTicks,
                  double ticksPerSecond, uint64_t beforeUs, uint64_t afterUs)
    {
        constexpr uint64_t MaxAgeUs = 100000;
        const auto submit = feedback.submissionTimeUs;
        if (m_TargetUs && submit >= m_TargetUs && submit - m_TargetUs <= MaxAgeUs) {
            feedback.latchSampleValid = true;
            feedback.latchSubmissionId = m_Id;
            feedback.latchTimeKind = Vrr13::PresentationTimeKind::DisplayEstimate;
            feedback.latchTimeUs = m_TargetUs;
            feedback.presentationUncertaintyUs = m_ClockErrorUs;
        }
        m_TargetUs = 0;
        if (!submit || beforeUs < submit || afterUs < beforeUs || afterUs - beforeUs > 500 ||
                !nowTicks || outputTicks <= nowTicks || !std::isfinite(ticksPerSecond) ||
                ticksPerSecond <= 0) return;

        const double delayUs = double(outputTicks - nowTicks) * 1000000.0 / ticksPerSecond;
        if (delayUs > MaxAgeUs || afterUs > UINT64_MAX - MaxAgeUs) return;
        const auto target = beforeUs + (afterUs - beforeUs) / 2 + uint64_t(delayUs + 0.5);
        if (target <= afterUs || target - submit > MaxAgeUs) return;
        m_Id = feedback.submissionId;
        m_TargetUs = target;
        m_ClockErrorUs = (afterUs - beforeUs + 1) / 2 + 1;
    }

private:
    uint64_t m_Id = 0, m_TargetUs = 0, m_ClockErrorUs = 0;
};
