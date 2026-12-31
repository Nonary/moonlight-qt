#pragma once

#include <windows.h>

#include <cmath>
#include <vector>

namespace D3D11DisplayConfig {

struct TargetMode {
    const DISPLAYCONFIG_MODE_INFO* mode = nullptr;
    bool indexed = false;
};

inline TargetMode findTargetMode(const DISPLAYCONFIG_PATH_INFO& path,
                                 const std::vector<DISPLAYCONFIG_MODE_INFO>& modes)
{
    const bool virtualMode = (path.flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) != 0;
    const UINT32 index = virtualMode ? path.targetInfo.targetModeInfoIdx : path.targetInfo.modeInfoIdx;
    const UINT32 invalidIndex = virtualMode ? DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID :
        DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
    const auto matchesTarget = [&](const DISPLAYCONFIG_MODE_INFO& mode) {
        return mode.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET && mode.id == path.targetInfo.id &&
            mode.adapterId.HighPart == path.targetInfo.adapterId.HighPart &&
            mode.adapterId.LowPart == path.targetInfo.adapterId.LowPart;
    };

    if (index != invalidIndex) {
        if (index < modes.size() && matchesTarget(modes[index])) {
            return {&modes[index], true};
        }
        return {};
    }

    // Windows can omit the index while returning the target's physical timing
    // in the same snapshot. Resolve it only for an active, available target.
    if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) || !path.targetInfo.targetAvailable) {
        return {};
    }

    const DISPLAYCONFIG_MODE_INFO* match = nullptr;
    for (const auto& mode : modes) {
        if (!matchesTarget(mode)) {
            continue;
        }
        if (match) {
            return {};
        }
        match = &mode;
    }
    if (!match) {
        return {};
    }

    const auto& signal = match->targetMode.targetVideoSignalInfo;
    if (!signal.pixelRate || !signal.hSyncFreq.Numerator || !signal.hSyncFreq.Denominator ||
            !signal.vSyncFreq.Numerator || !signal.vSyncFreq.Denominator ||
            !signal.activeSize.cx || !signal.activeSize.cy ||
            signal.totalSize.cx < signal.activeSize.cx || signal.totalSize.cy < signal.activeSize.cy) {
        return {};
    }
    // Match replay's three relative rate checks. Comparing VSync to the
    // pixel clock as well catches errors that compound across both axes.
    // Leave a margin below replay's 100 ppm cutoff for rounding differences
    // between platforms that use different long double precisions.
    constexpr long double tolerancePpm = 100.0L - 0.000001L;
    const auto withinTolerance = [=](long double observed, long double expected) {
        return std::fabs(observed - expected) / expected * 1000000.0L <= tolerancePpm;
    };
    const auto pixelRate = static_cast<long double>(signal.pixelRate);
    const auto hsync = static_cast<long double>(signal.hSyncFreq.Numerator) / signal.hSyncFreq.Denominator;
    const auto vsync = static_cast<long double>(signal.vSyncFreq.Numerator) / signal.vSyncFreq.Denominator;
    const auto totalWidth = static_cast<long double>(signal.totalSize.cx);
    const auto totalHeight = static_cast<long double>(signal.totalSize.cy);
    if (!withinTolerance(hsync, pixelRate / totalWidth) ||
            !withinTolerance(vsync, hsync / totalHeight) ||
            !withinTolerance(vsync, pixelRate / (totalWidth * totalHeight))) {
        return {};
    }
    return {match, false};
}

}
