#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <unordered_set>

#include "../../timinggraph.h"
#include "../ivrrframepresenter.h"

struct CaptureLatencyWindow {
    uint64_t medianLowUs = 0, medianHighUs = 0, p95LowUs = 0, p95HighUs = 0;
    bool valid = false;
    bool rangeOnly = false;
    double meanLowUs = 0, meanHighUs = 0;
};

struct CaptureLatencyStats {
    bool valid = false;
    Vrr13::PresentationTimeKind displayKind = Vrr13::PresentationTimeKind::Unavailable;
    uint64_t medianUs = 0;
    uint64_t p95Us = 0;
    uint64_t uncertaintyUs = 0;
    size_t eligible = 0;
    size_t displayed = 0;
    CaptureLatencyWindow displayWindow;
    VrrNativePresentationBackend backend = VrrNativePresentationBackend::Unknown;
    // Without a negotiated clock only the local decoder-to-display span
    // can replace the decoder-to-Present term of the stage average.
    bool fromDecoderOutput = false;
    double meanUs = 0;
};

// PacerTelemetry serializes access. The present ID can arrive several frames
// later, so keep the submission and its display result in the same record.
class CaptureLatency {
public:
    void clear()
    {
        m_Next = m_Size = 0;
        m_LastId = 0;
        m_HaveId = false;
        m_Captures.clear();
    }

    void record(const Overlay::TimingGraphInput& event, uint64_t hostStartUs,
                int64_t offsetUs, uint64_t uncertaintyUs, uint64_t displayUncertaintyUs,
                Vrr13::PresentationTimeKind displayKind = Vrr13::PresentationTimeKind::DisplayEvent,
                uint64_t fixedPeriodNs = 0)
    {
        using Vrr13::PresentationTimeKind;
        if (event.refreshDisjoint || (event.backend && event.backend != m_Backend)) {
            clear();
            m_Backend = event.backend;
        }

        bool newSubmission = event.submitted && event.submissionUs;
        if (newSubmission && event.idValid) {
            if (m_HaveId && event.submissionId < m_LastId) {
                clear();
            }
            newSubmission = !m_HaveId || event.submissionId != m_LastId;
            m_LastId = event.submissionId;
            m_HaveId = true;
        }

        if (newSubmission && hostStartUs && m_Captures.count(hostStartUs) == 0) {
            uint64_t captureUs;
            if (mapCaptureTime(hostStartUs, offsetUs, captureUs) &&
                    captureUs <= event.submissionUs &&
                    event.submissionUs - captureUs < WindowUs) {
                if (m_Size == m_Samples.size()) {
                    m_Captures.erase(m_Samples[m_Next].hostStartUs);
                }
                m_Captures.insert(hostStartUs);
                m_Samples[m_Next] = {event.submissionUs, event.submissionId,
                                     hostStartUs, captureUs, uncertaintyUs, 0, 0, 0, fixedPeriodNs, event.idValid,
                                     PresentationTimeKind::Unavailable};
                m_Next = (m_Next + 1) % m_Samples.size();
                m_Size = (std::min)(m_Size + 1, m_Samples.size());
            }
        }

        // A reference belongs to SyncRefreshCount, potentially many refreshes
        // away from the image. Match its PresentCount first, then project only
        // a synchronized fixed-refresh submission in this output epoch.
        const bool refresh = event.refreshValid && !event.refreshDisjoint &&
            displayKind == PresentationTimeKind::RefreshReference;
        if (!refresh && (!event.displayValid || !event.displayUs ||
                (displayKind != PresentationTimeKind::DisplayEvent &&
                 displayKind != PresentationTimeKind::DisplayEstimate))) return;

        const auto id = refresh ? event.refreshReportedId : event.displayId;
        for (size_t i = 0; i < m_Size; ++i) {
            auto& sample = m_Samples[(m_Next + m_Samples.size() - 1 - i) % m_Samples.size()];
            if (!sample.idValid) continue;
            if (sample.id < id) break;
            if (sample.id != id) continue;
            if (sample.evidenceTime() && !(displayKind == PresentationTimeKind::DisplayEvent &&
                    sample.displayKind == PresentationTimeKind::DisplayEstimate)) break;

            if (refresh && !sample.fixedPeriodNs) {
                // With variable refresh or tearing the ID still proves the
                // image arrived between Present entry and this successful
                // poll. Store the first bound only, never a made-up midpoint.
                if (event.refreshObservedUs >= sample.submissionUs &&
                        event.refreshObservedUs - sample.submissionUs <= MaxReportAgeUs) {
                    sample.displayObservedUs = event.refreshObservedUs;
                    sample.displayKind = PresentationTimeKind::DisplayEstimate;
                }
                break;
            }
            const auto endUs = refresh ? projectRefresh(event, sample.submissionUs, sample.fixedPeriodNs)
                                       : event.displayUs;
            if (endUs >= sample.submissionUs && endUs - sample.submissionUs < DisplayFreshnessUs) {
                sample.displayUs = endUs;
                sample.displayObservedUs = refresh ? event.refreshObservedUs : 0;
                sample.displayUncertaintyUs = refresh ?
                    (std::max)(endUs - sample.submissionUs, event.refreshObservedUs - endUs) :
                    displayUncertaintyUs;
                sample.displayKind = refresh ? PresentationTimeKind::DisplayEstimate : displayKind;
            }
            break;
        }
    }

    CaptureLatencyStats stats(uint64_t nowUs) const
    {
        using Vrr13::PresentationTimeKind;
        CaptureLatencyStats stats;
        stats.backend = VrrNativePresentationBackend(m_Backend);
        for (size_t i = 0; i < m_Size; ++i) {
            const auto& sample = m_Samples[i];
            if (!inWindow(nowUs, sample.evidenceTime(), DisplayFreshnessUs)) continue;
            stats.displayKind = sample.displayKind;
            if (sample.displayKind == PresentationTimeKind::DisplayEvent) break;
        }
        const bool useDisplay = stats.displayKind != PresentationTimeKind::Unavailable;
        const auto coverageKind = useDisplay ? stats.displayKind : PresentationTimeKind::DisplayEvent;

        const bool boundDisplay = stats.displayKind == PresentationTimeKind::DisplayEstimate;
        std::array<uint64_t, Capacity> sorted, earliest, latest;
        size_t count = 0, bounded = 0;
        uint64_t totalUs = 0;
        double totalLowUs = 0, totalHighUs = 0;
        for (size_t i = 0; i < m_Size; ++i) {
            const auto& sample = m_Samples[i];
            if (!inWindow(nowUs, sample.submissionUs, WindowUs)) {
                continue;
            }
            ++stats.eligible;
            const bool displayed = sample.displayKind == coverageKind &&
                inWindow(nowUs, sample.evidenceTime(), WindowUs);
            stats.displayed += displayed;
            if (useDisplay && !displayed) continue;

            const uint64_t endUs = useDisplay ? sample.displayUs : sample.submissionUs;
            if (endUs) {
                sorted[count++] = endUs - sample.captureUs;
                totalUs += endUs - sample.captureUs;
            }
            stats.uncertaintyUs = (std::max)(stats.uncertaintyUs, addSaturating(sample.clockUncertaintyUs,
                useDisplay ? sample.displayUncertaintyUs : 0));
            if (boundDisplay && sample.displayObservedUs && sample.displayObservedUs <= nowUs) {
                // The matched event cannot precede this frame's Present entry
                // or follow this poll. Expand only for clock/µs quantization;
                // never reflect late polling back across the point estimate.
                const uint64_t error = addSaturating(sample.clockUncertaintyUs, 1);
                const uint64_t submit = sample.submissionUs - sample.captureUs;
                earliest[bounded] = submit - (std::min)(submit, error);
                latest[bounded] = addSaturating(sample.displayObservedUs - sample.captureUs, error);
                totalLowUs += earliest[bounded];
                totalHighUs += latest[bounded];
                ++bounded;
            }
        }

        if (count) {
            std::sort(sorted.begin(), sorted.begin() + count);
            stats.valid = true;
            stats.meanUs = double(totalUs) / count;
            const size_t median = (count - 1) / 2, p95 = (count * 95 + 99) / 100 - 1;
            stats.medianUs = sorted[median];
            stats.p95Us = sorted[p95];
        }
        if (bounded && bounded == stats.displayed) {
            // Quantile bounds use the same frames, but the order of the
            // lower, estimated and upper timestamps need not agree. If any
            // matched frame lacks a point estimate, show only the ranges.
            std::sort(earliest.begin(), earliest.begin() + bounded);
            std::sort(latest.begin(), latest.begin() + bounded);
            const size_t median = (bounded - 1) / 2, p95 = (bounded * 95 + 99) / 100 - 1;
            stats.displayWindow = {earliest[median], latest[median], earliest[p95], latest[p95],
                                   true, bounded != count, totalLowUs / bounded, totalHighUs / bounded};
            stats.valid = true;
        }
        return stats;
    }

private:
    static constexpr uint64_t MaxReportAgeUs = 100000;
    static constexpr uint64_t WindowUs = 5000000;
    static constexpr uint64_t DisplayFreshnessUs = 2000000;
    // Keep the full five seconds at the CLI's 480 FPS limit.
    static constexpr size_t Capacity = 2560;

    static uint64_t projectRefresh(const Overlay::TimingGraphInput& event,
                                   uint64_t submitUs, uint64_t periodNs)
    {
        const auto observed = event.refreshObservedUs;
        const auto anchor = event.refreshTimeUs;
        if (!periodNs || periodNs > MaxReportAgeUs * 1000 || !anchor ||
                observed < anchor || observed - anchor > MaxReportAgeUs ||
                observed < submitUs || observed - submitUs > MaxReportAgeUs) return 0;

        // Unwrap just the short signed 32-bit refresh distance. Reject a
        // stale or impossible projection rather than clamping it to the poll.
        const uint32_t ticks = uint32_t(event.refreshPresentSequence - event.refreshSyncSequence);
        const int64_t delta = ticks <= INT32_MAX ? int64_t(ticks) : int64_t(ticks) - (1LL << 32);
        const uint64_t offset = (uint64_t(delta < 0 ? -delta : delta) * periodNs + 500) / 1000;
        if (delta < 0 ? offset >= anchor : offset > observed - anchor) return 0;
        const auto refresh = delta < 0 ? anchor - offset : anchor + offset;
        return refresh >= submitUs ? refresh : 0;
    }

    static uint64_t addSaturating(uint64_t a, uint64_t b)
    {
        return a + (std::min)(b, (std::numeric_limits<uint64_t>::max)() - a);
    }

    static bool inWindow(uint64_t nowUs, uint64_t sampleUs, uint64_t windowUs)
    {
        return sampleUs && nowUs >= sampleUs && nowUs - sampleUs < windowUs;
    }

    static bool mapCaptureTime(uint64_t hostUs, int64_t offsetUs, uint64_t& clientUs)
    {
        if (offsetUs < 0) {
            const auto magnitude = static_cast<uint64_t>(-(offsetUs + 1)) + 1;
            if (magnitude >= hostUs) {
                return false;
            }
            clientUs = hostUs - magnitude;
        }
        else {
            const auto offset = static_cast<uint64_t>(offsetUs);
            if (hostUs > (std::numeric_limits<uint64_t>::max)() - offset) {
                return false;
            }
            clientUs = hostUs + offset;
        }
        return true;
    }

    struct Sample {
        uint64_t submissionUs, id, hostStartUs, captureUs, clockUncertaintyUs;
        uint64_t displayUs, displayUncertaintyUs, displayObservedUs;
        uint64_t fixedPeriodNs;
        bool idValid;
        Vrr13::PresentationTimeKind displayKind;

        uint64_t evidenceTime() const { return displayUs ? displayUs : displayObservedUs; }
    };

    std::array<Sample, Capacity> m_Samples;
    std::unordered_set<uint64_t> m_Captures;
    size_t m_Next = 0, m_Size = 0;
    uint64_t m_LastId = 0;
    uint32_t m_Backend = 0;
    bool m_HaveId = false;
};
