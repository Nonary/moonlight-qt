#pragma once

#include "ffmpeg-renderers/pacer/capturelatency.h"

#include <cstdio>
#include <optional>
#include <string>

namespace PerformanceStats {
inline std::string formatVrr(uint64_t bufferUs, uint64_t extraDelayUs,
                             std::optional<double> pacingScore, uint64_t goalPpm)
{
    char score[32] = "collecting";
    if (pacingScore) {
        std::snprintf(score, sizeof(score), "%.2f%%", *pacingScore);
    }

    char goal[32] = "N/A";
    if (goalPpm) {
        std::snprintf(goal, sizeof(goal), "%.2f%%", goalPpm / 10000.0);
    }

    char text[128];
    std::snprintf(text, sizeof(text), "Adaptive buffer: %.2f ms\nPacing score: %s | Goal: %s\n",
                  (bufferUs + extraDelayUs) / 1000.0, score, goal);
    return text;
}

inline std::optional<double> estimateLatencyToPresent(double hostMs, uint32_t rttMs, double receiveMs,
                                                       double decodeMs, double presentMs)
{
    if (hostMs <= 0 || rttMs == 0) {
        return std::nullopt;
    }

    // The measured decode and presentation spans already include actual waits.
    // Half of control RTT approximates transit to the first video packet.
    return hostMs + rttMs / 2.0 + receiveMs + decodeMs + presentMs;
}

inline std::string formatGlassToGlass(const CaptureLatencyStats& capture,
                                      std::optional<double> latencyToPresent = std::nullopt)
{
    constexpr auto label = "Glass to Glass Latency (estimate)";
    char text[128];
    if (!capture.valid || capture.displayKind == Vrr13::PresentationTimeKind::Unavailable) {
        if (latencyToPresent) {
            std::snprintf(text, sizeof(text), "%s: %.2f ms (to Present)\n", label, *latencyToPresent);
        }
        else {
            std::snprintf(text, sizeof(text), "%s: N/A\n", label);
        }
    }
    else {
        // Round the timing uncertainty upward to the displayed precision.
        const double boundMs =
            (capture.uncertaintyUs / 100 + (capture.uncertaintyUs % 100 != 0)) / 10.0;
        std::snprintf(text, sizeof(text), "%s: %.1f / %.1f / \xC2\xB1%.1f ms\n",
                      label, capture.medianUs / 1000.0, capture.p95Us / 1000.0, boundMs);
    }
    return text;
}
}
