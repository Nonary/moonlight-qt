#pragma once

#include <windows.h>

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
    return {match, false};
}

}
