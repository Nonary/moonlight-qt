#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace Vrr13 {

// Fixed refresh shows a frame on the first refresh whose compositor cutoff it
// made. Inside one refresh window the submission time never reaches the
// screen: the compositor holds the frame until its refresh. Crossing a cutoff
// moves the frame by a whole refresh. Sub-refresh retiming or buffering can
// therefore only cost latency (when it pushes a frame past a cutoff) and never
// smooth anything the compositor would not already absorb.
//
// This model learns the refresh grid and the compositor cutoff from display
// feedback and places every frame on a refresh. With Frame Pacing it keeps one
// frame per refresh: a frame waits for the refresh before its intended slot
// (so a mailbox never replaces it and a FIFO never queues two), and is
// otherwise submitted as soon as it is ready. A late frame lands on a later
// refresh, which is a whole refresh of standing lead for the frames that
// follow. That lead is kept while the frames' own readiness shows that one
// refresh earlier would miss more often than the timing target allows. When
// lead is no longer needed, slower streams can use an earlier free refresh.
// At one frame per refresh, a ready successor can replace the current frame.
class RefreshSlots {
public:
    static constexpr uint64_t DefaultCutoffLeadUs = 2000;
    static constexpr uint64_t MinimumCutoffLeadUs = 250;
    static constexpr size_t GridSamplesRequired = 8;
    static constexpr size_t LeadSamples = 256;
    static constexpr uint64_t BucketUs = 250000;
    static constexpr size_t Buckets = 1200; // 300 s, the longest score history.
    static constexpr uint64_t MinimumReleaseEvidenceUs = 2000000;
    // A frame that needed lead this recently means the phase is near a
    // cutoff; releasing then would trade one refresh for repeated misses.
    static constexpr uint64_t ReleaseQuietUs = 2000000;

    enum class CadencePolicy {
        Unpaced,
        ConfirmedOccupancy,
        // Historical replay policies.
        PreserveSourceGaps,
        BoundAllIntervals,
        SkippedFrames,
        TrackSourcePhase,
    };

    struct Config {
        uint64_t periodUs = 0;
        uint64_t targetPerMillion = 990000;
        uint64_t windowUs = 60000000;
        uint64_t guardUs = 250;
        CadencePolicy cadencePolicy = CadencePolicy::ConfirmedOccupancy;
        int nominalRefreshHz = 0;
    };

    enum class Release : uint8_t {
        None,
        Lead,   // drop this frame; its successor takes this refresh
        Late,   // drop this late frame for a successor that makes its refresh
    };

    struct Plan {
        bool valid = false;
        uint64_t sourceUs = 0;
        uint64_t refreshUs = 0;         // planned refresh
        uint64_t cutoffUs = 0;          // last submission that can still show on it
        uint64_t holdUntilUs = 0;       // earliest submission (0: none)
        uint64_t earliestRefreshUs = 0; // first refresh the expected readiness could make
        uint64_t leadZeroRefreshUs = 0; // the refresh it would occupy without standing lead
        uint64_t standingUs = 0;        // whole refreshes of lead beyond that refresh
        uint64_t skippedCadenceUs = 0; // unshortened cadence for deciding whether a frame is late
        int64_t cadenceRemainder = 0; // microseconds scaled by the nominal rate when available
        int frameNumber = -1;
        Release release = Release::None;
        uint64_t replacementWaitUs = 0; // how long to wait for the successor
    };

    struct Stats {
        bool gridValid = false;
        uint64_t periodUs = 0, cutoffLeadUs = 0, standingUs = 0;
        // Frames in the timing history, those that slipped a refresh, and
        // those that needed a refresh of lead to make the one they showed on.
        uint64_t frames = 0, missed = 0, neededLead = 0;
        uint64_t slips = 0, releases = 0;
    };

    void configure(const Config& config)
    {
        const bool gridChanged = config.periodUs != m_Config.periodUs;
        m_Config = config;
        if (gridChanged) resetGrid();
    }

    const Config& config() const { return m_Config; }

    void reset()
    {
        const auto config = m_Config;
        *this = RefreshSlots{};
        m_Config = config;
    }

    // A source or presenter epoch changed: keep the display grid, restart the
    // refresh sequence.
    void breakSequence()
    {
        m_HaveShown = false;
        m_LastStandingUs = 0;
        m_LastSkippedCadenceUs = 0;
        m_LastCadenceUs = 0;
        m_CadenceRemainder = 0;
        m_LastCadenceSubmissionUs = 0;
        m_LastShownFrameNumber = -1;
        m_ReleasePending = false;
        m_PendingValid = false;
    }

    void resetGrid()
    {
        m_PhaseUs = 0;
        m_PeriodUs = m_Config.periodUs;
        m_GridSamples = m_GridOutliers = 0;
        m_MadeLeads = {};
        m_MissedLeads = {};
        m_MadeCount = m_MissedCount = 0;
        breakSequence();
    }

    bool gridValid() const
    {
        return m_Config.periodUs && m_PhaseUs && m_GridSamples >= GridSamplesRequired;
    }

    uint64_t periodUs() const { return m_PeriodUs ? m_PeriodUs : m_Config.periodUs; }

    // A refresh instant reported by the display path: a presentation event,
    // a compositor scanout estimate or a refresh reference.
    void observeRefresh(uint64_t displayUs)
    {
        if (!m_Config.periodUs || !displayUs) return;
        if (!m_PhaseUs) {
            m_PhaseUs = displayUs;
            m_PeriodUs = m_Config.periodUs;
            m_GridSamples = 1;
            return;
        }
        const int64_t period = int64_t(periodUs());
        const int64_t delta = int64_t(displayUs) - int64_t(m_PhaseUs);
        const int64_t steps = delta >= 0 ? (delta + period / 2) / period : -((-delta + period / 2) / period);
        const int64_t residual = delta - steps * period;
        if (std::abs(residual) > period / 4) {
            // A refresh-rate or output change shows up as persistent disagreement.
            if (++m_GridOutliers >= GridSamplesRequired) {
                m_PhaseUs = displayUs;
                m_PeriodUs = m_Config.periodUs;
                m_GridSamples = 1;
                m_GridOutliers = 0;
                breakSequence();
            }
            return;
        }
        m_GridOutliers = 0;
        if (steps > 0 && steps <= 1024) {
            // The nominal period is a whole-Hz approximation. Learn the actual
            // period slowly from the residual accumulated over these refreshes.
            const int64_t nominal = int64_t(m_Config.periodUs);
            const int64_t corrected = period + residual / (steps * 8);
            m_PeriodUs = uint64_t(std::clamp(corrected, nominal - nominal / 100, nominal + nominal / 100));
        }
        m_PhaseUs = uint64_t(int64_t(m_PhaseUs) + std::max<int64_t>(steps, 0) * period + residual / 4);
        m_GridSamples = std::min<size_t>(m_GridSamples + 1, 1u << 20);
        if (m_HaveShown && m_Config.cadencePolicy == CadencePolicy::ConfirmedOccupancy) {
            // These are slot identities on the learned grid. Repeatedly adding
            // the rounded 16667 us period would push the FIFO hold a full
            // refresh late every 50000 frames at 60 Hz. A DXGI clock reference
            // refines the grid even when it cannot identify a displayed frame.
            m_LastShownUs = nearestRefresh(m_LastShownUs);
            m_LastCadenceUs = nearestRefresh(m_LastCadenceUs);
            if (m_LastSkippedCadenceUs) m_LastSkippedCadenceUs = nearestRefresh(m_LastSkippedCadenceUs);
        }
    }

    // A frame's submission and the refresh it was reported on.
    void observePresented(uint64_t submittedUs, uint64_t displayUs, uint64_t predecessorDisplayUs)
    {
        if (!gridValid() || !submittedUs || displayUs <= submittedUs) return;
        const uint64_t period = periodUs();
        const uint64_t first = refreshAfter(submittedUs);
        if (first <= submittedUs || displayUs + period / 2 < first) return;
        const uint64_t lead = first - submittedUs;
        if (lead > period) return;
        const uint64_t refreshes = (displayUs - first + period / 2) / period;
        // The next refresh was empty if the predecessor had already shown.
        const bool missedCutoff = refreshes == 1 && predecessorDisplayUs &&
            predecessorDisplayUs + period / 2 < first;
        if (refreshes == 0) {
            m_MadeLeads[m_MadeCount++ % m_MadeLeads.size()] = lead;
        }
        else if (missedCutoff) {
            // The first refresh after this submission showed nothing new: the
            // submission missed its cutoff rather than waiting behind a queue.
            m_MissedLeads[m_MissedCount++ % m_MissedLeads.size()] = lead;
        }
        if (m_Config.cadencePolicy == CadencePolicy::ConfirmedOccupancy &&
                submittedUs == m_LastCadenceSubmissionUs &&
                (refreshes == 0 || missedCutoff)) {
            // Only the latest submission can still anchor the next plan.
            m_LastShownUs = m_LastCadenceUs = nearestRefresh(displayUs);
        }
    }

    // Time from a refresh's cutoff to the refresh. Bounded by the shortest
    // lead that made its refresh and the longest that missed one.
    uint64_t cutoffLeadUs() const
    {
        const uint64_t period = periodUs();
        uint64_t made = 0, missed = 0;
        cutoffBounds(made, missed);
        uint64_t lead = DefaultCutoffLeadUs;
        if (made && missed && missed < made) lead = missed + (made - missed) / 2;
        else if (made) lead = std::min(made, DefaultCutoffLeadUs);
        else if (missed) lead = std::max(missed + m_Config.guardUs, DefaultCutoffLeadUs);
        return std::clamp<uint64_t>(lead, MinimumCutoffLeadUs, std::max<uint64_t>(MinimumCutoffLeadUs, period / 2));
    }

    uint64_t refreshAtOrAfter(uint64_t timeUs) const
    {
        const int64_t period = int64_t(periodUs());
        const int64_t delta = int64_t(timeUs) - int64_t(m_PhaseUs);
        const int64_t steps = delta >= 0 ? (delta + period - 1) / period : -((-delta) / period);
        return uint64_t(int64_t(m_PhaseUs) + steps * period);
    }

    uint64_t refreshAfter(uint64_t timeUs) const { return refreshAtOrAfter(timeUs + 1); }

    // First refresh a submission at this time can still show on.
    uint64_t refreshForSubmission(uint64_t submissionUs) const
    {
        return refreshAtOrAfter(submissionUs + cutoffLeadUs());
    }

    // Plan a frame expected to be ready for submission at readyUs. Use its
    // source clock position when continuous, the fitted source period to
    // distinguish multi-refresh cadence, and frame numbers to detect skips.
    Plan plan(uint64_t readyUs, uint64_t sourceUs, uint64_t nowUs, int frameNumber = -1,
              bool sourceDiscontinuity = false, uint64_t sourcePeriodUs = 0)
    {
        Plan p;
        m_PendingValid = false;
        if (!gridValid()) return p;
        const uint64_t period = periodUs();
        const uint64_t cutoffLead = cutoffLeadUs();
        p.valid = true;
        p.sourceUs = sourceUs;
        p.frameNumber = frameNumber;
        p.earliestRefreshUs = refreshAtOrAfter(readyUs + m_Config.guardUs + cutoffLead);
        p.refreshUs = p.earliestRefreshUs;
        p.leadZeroRefreshUs = p.earliestRefreshUs;
        if (m_Config.cadencePolicy != CadencePolicy::Unpaced && m_HaveShown) {
            const bool reconcileOccupancy = m_Config.cadencePolicy == CadencePolicy::ConfirmedOccupancy;
            const bool trackPhase = reconcileOccupancy || m_Config.cadencePolicy == CadencePolicy::TrackSourcePhase;
            const bool unsettledSource = trackPhase && sourceDiscontinuity;
            const bool skipped = m_LastShownFrameNumber >= 0 &&
                int64_t(frameNumber) - m_LastShownFrameNumber > 1 + int(m_ReleasePending);
            const uint64_t sourceDeltaUs = sourceUs > m_LastShownSourceUs ? sourceUs - m_LastShownSourceUs : 0;
            uint64_t steps = 1;
            if (trackPhase && !unsettledSource) {
                // Carry the fractional part so clean below-refresh delivery
                // follows the source rate across several intervals.
                const int64_t rate = reconcileOccupancy ? m_Config.nominalRefreshHz : 0;
                const int64_t scale = std::max<int64_t>(1, rate);
                // Keep the nominal fraction when applying the grid's learned
                // adjustment. A rounded deadline need not round the cadence.
                const int64_t cadencePeriod = rate > 0 ?
                    1000000 + (int64_t(period) - int64_t(m_Config.periodUs)) * rate : int64_t(period);
                const int64_t movement = int64_t(sourceDeltaUs) * scale + m_CadenceRemainder;
                steps = std::max<int64_t>(1, (movement + cadencePeriod / 2) / cadencePeriod);
                // Short intervals still occupy at least one slot. Keep the
                // full error across consecutive frames so a compensating
                // long interval doesn't add another slot on every cycle.
                p.cadenceRemainder = movement - int64_t(steps) * cadencePeriod;
                if (!reconcileOccupancy || skipped)
                    p.cadenceRemainder = std::max(-cadencePeriod / 2, p.cadenceRemainder);
                else if (steps == 1 && p.cadenceRemainder > 0 &&
                         p.earliestRefreshUs > m_LastCadenceUs + period + period / 4) {
                    // Readiness already crossed the slot boundary that the
                    // fractional interval was approaching. Count it once.
                    p.cadenceRemainder -= cadencePeriod;
                }
            }
            else if (!trackPhase) {
                steps = std::max<uint64_t>(1, (sourceDeltaUs + period / 2) / period);
            }
            if (m_ReleasePending && steps > 1) --steps;
            uint64_t cadence = (trackPhase ? m_LastCadenceUs : m_LastShownUs) + steps * period;
            const uint64_t nextFree = m_LastShownUs + period;
            const uint64_t firstAvailable = std::max(nextFree, p.earliestRefreshUs);
            const bool singleRefreshCadence = sourcePeriodUs && sourcePeriodUs < period + period / 2;
            // Even when an interval rounds to one refresh (e.g. 50 FPS on
            // 60 Hz), a slower source leaves free slots to absorb a delay.
            // Keep near-matched clocks within the planning guard on the
            // replacement policy so small fitting errors don't disable it.
            const bool belowRefresh = reconcileOccupancy && sourcePeriodUs > period + m_Config.guardUs;
            p.holdUntilUs = m_LastShownUs + m_Config.guardUs;
            // Near the cutoff the cadence estimate can precede the occupied
            // slot by one refresh. Its successor must have a reachable
            // deadline after the hold, even on a single-refresh cadence.
            if (reconcileOccupancy) cadence = std::max(cadence, nextFree);
            if (unsettledSource) {
                // Start at the first free refresh when the source phase jumps.
                cadence = firstAvailable;
            }
            else if (m_Config.cadencePolicy == CadencePolicy::BoundAllIntervals ||
                     (reconcileOccupancy && !skipped && singleRefreshCadence)) {
                // When the fitted interval rounds to one refresh, a long
                // interval followed by a phase reset can repeatedly leave
                // a usable slot empty. Let readiness account for any extra
                // slots. Historical BoundAllIntervals did this at every rate.
                cadence = std::min(cadence, firstAvailable);
            }
            else if (trackPhase || m_Config.cadencePolicy == CadencePolicy::SkippedFrames) {
                if (skipped) {
                    // Bound occupancy for a survivor, retaining source phase
                    // for lateness decisions until it catches up.
                    if (firstAvailable < cadence) {
                        p.skippedCadenceUs = cadence;
                        cadence = firstAvailable;
                    }
                }
                else {
                    p.holdUntilUs = std::max(p.holdUntilUs, cadence - period + m_Config.guardUs);
                }
            }
            if (trackPhase && !unsettledSource && m_LastSkippedCadenceUs)
                p.skippedCadenceUs = std::max(p.skippedCadenceUs, m_LastSkippedCadenceUs + steps * period);
            // The lead belongs to the sequence: a late frame that uses it up
            // still needed it. Its predecessor shows how much the cadence carries.
            const uint64_t sequenceLead = unsettledSource ? 0 : (m_LastStandingUs + period / 4) / period * period;
            p.leadZeroRefreshUs = cadence - std::min(cadence, sequenceLead);
            if (p.earliestRefreshUs <= cadence + period / 4) {
                p.refreshUs = std::max(cadence, p.earliestRefreshUs);
                p.standingUs = p.refreshUs - p.earliestRefreshUs;
                if (!unsettledSource && p.standingUs + period / 4 >= period && canRelease(nowUs)) {
                    if (belowRefresh) {
                        // Shed sustained lead into a free slot without
                        // waiting for a replacement or discarding a frame.
                        if (sequenceLead && p.refreshUs >= firstAvailable + period) {
                            p.refreshUs -= period;
                            p.standingUs -= period;
                            p.holdUntilUs = p.refreshUs - period + m_Config.guardUs;
                        }
                    }
                    else {
                        p.release = Release::Lead;
                        p.replacementWaitUs = std::min<uint64_t>(p.standingUs + period / 4, 20000);
                    }
                }
            }
            else {
                // Too late for its refresh. When the target allows the miss,
                // its successor takes the refresh this frame would show on,
                // as a mailbox would; otherwise it lands late and the frames
                // after it keep a refresh of lead.
                const uint64_t lateCadence = trackPhase ? std::max(cadence, p.skippedCadenceUs) :
                    m_LastSkippedCadenceUs ? std::max(cadence, m_LastSkippedCadenceUs + steps * period) : cadence;
                if (p.earliestRefreshUs <= lateCadence + period / 4) {
                    // This is a return to source phase after an early
                    // survivor. The intervening refresh was left free.
                    p.leadZeroRefreshUs = lateCadence;
                }
                else if (!belowRefresh && canRelease(nowUs)) {
                    p.release = Release::Late;
                    p.replacementWaitUs = std::min<uint64_t>(period, 20000);
                }
            }
        }
        p.cutoffUs = p.refreshUs - cutoffLead;
        m_Pending = p;
        m_PendingValid = true;
        return p;
    }

    // The planned frame was submitted or dropped. readyUs is when it was
    // prepared and could have been submitted. Returns the refresh it shows on.
    uint64_t observeSubmission(bool submitted, uint64_t submissionUs, uint64_t readyUs, uint64_t atUs)
    {
        if (!m_PendingValid || !gridValid()) {
            m_PendingValid = false;
            return 0;
        }
        const Plan p = m_Pending;
        m_PendingValid = false;
        if (!submitted) {
            if (p.release != Release::None) ++m_Stats.releases;
            // A late frame dropped for its successor needed lead it did not
            // have. A released lead hands its refresh to the successor; a
            // late frame's successor already counts the skipped source frame.
            if (p.release == Release::Late) record(atUs, false, true);
            m_ReleasePending = p.release == Release::Lead;
            return 0;
        }
        const uint64_t period = periodUs();
        const bool reconcileOccupancy = m_Config.cadencePolicy == CadencePolicy::ConfirmedOccupancy;
        const uint64_t cutoffLead = cutoffLeadUs();
        uint64_t shown = std::max(p.refreshUs, refreshAtOrAfter(submissionUs + cutoffLead));
        if (m_HaveShown) shown = std::max(shown, m_LastShownUs + period);
        const bool missed = shown > p.refreshUs + period / 2;
        if (missed) ++m_Stats.slips;
        // Would the frame have made the refresh it occupies without lead?
        // The handoff after its hold is part of that answer; the hold is not.
        const uint64_t heldUntil = std::max(readyUs, p.holdUntilUs);
        const uint64_t handoffUs = submissionUs > heldUntil ? submissionUs - heldUntil : 0;
        const uint64_t unheldUs = readyUs ? readyUs + handoffUs : submissionUs;
        const bool needed = unheldUs + m_Config.guardUs > p.leadZeroRefreshUs - cutoffLead;
        record(atUs, missed, needed);
        m_LastShownUs = shown;
        m_LastShownSourceUs = p.sourceUs;
        m_LastStandingUs = p.standingUs;
        m_LastSkippedCadenceUs = p.skippedCadenceUs;
        if (reconcileOccupancy || m_Config.cadencePolicy == CadencePolicy::TrackSourcePhase) {
            // Keep the conservative occupancy for the one-slot hold. Commit
            // the fractional steps from the submission's refresh, including
            // a slip only when it crosses the tighter occupancy cutoff.
            if (reconcileOccupancy) {
                // At high refresh rates the half-period planning limit can
                // be shorter than even the reduced occupancy prior.
                const auto occupancyLead = std::min(cutoffLead, occupancyCutoffLeadUs());
                m_LastCadenceUs = refreshAtOrAfter(submissionUs + occupancyLead);
            }
            else {
                m_LastCadenceUs = std::max(p.refreshUs, refreshAfter(submissionUs));
            }
            m_LastCadenceSubmissionUs = reconcileOccupancy ? submissionUs : 0;
            m_CadenceRemainder = p.cadenceRemainder;
            if (m_LastCadenceUs + period / 4 >= m_LastSkippedCadenceUs)
                m_LastSkippedCadenceUs = 0;
        }
        m_LastShownFrameNumber = p.frameNumber;
        m_HaveShown = true;
        m_ReleasePending = false;
        return shown;
    }

    // Scoring only: the refresh a submission lands on under compositor FIFO
    // ordering, without a plan.
    uint64_t observeUnplanned(uint64_t submissionUs)
    {
        if (!gridValid()) return 0;
        uint64_t shown = refreshForSubmission(submissionUs);
        if (m_HaveShown) shown = std::max(shown, m_LastShownUs + periodUs());
        m_LastShownUs = shown;
        m_HaveShown = true;
        return shown;
    }

    Stats stats() const
    {
        Stats s = m_Stats;
        s.gridValid = gridValid();
        s.periodUs = periodUs();
        s.cutoffLeadUs = gridValid() ? cutoffLeadUs() : 0;
        s.standingUs = m_PendingValid ? m_Pending.standingUs : 0;
        s.frames = m_Totals.frames;
        s.missed = m_Totals.missed;
        s.neededLead = m_Totals.needed;
        return s;
    }

private:
    struct Counts { uint64_t frames = 0, missed = 0, needed = 0; };
    struct Bucket { uint64_t tick = 0; Counts counts; };

    uint64_t nearestRefresh(uint64_t timeUs) const
    {
        return refreshAtOrAfter(timeUs - std::min(timeUs, periodUs() / 2));
    }

    void cutoffBounds(uint64_t& made, uint64_t& missed) const
    {
        for (size_t i = 0; i < std::min(m_MadeCount, m_MadeLeads.size()); ++i)
            made = made ? std::min(made, m_MadeLeads[i]) : m_MadeLeads[i];
        for (size_t i = 0; i < std::min(m_MissedCount, m_MissedLeads.size()); ++i)
            missed = std::max(missed, m_MissedLeads[i]);
    }

    uint64_t occupancyCutoffLeadUs() const
    {
        uint64_t made = 0, missed = 0;
        cutoffBounds(made, missed);
        const uint64_t prior = made ? std::min(made, DefaultCutoffLeadUs) : DefaultCutoffLeadUs;
        // Keep the uncertainty margin out of the committed cadence. Prefer
        // the earlier slot near the prior cutoff until reports bound a miss.
        const uint64_t lower = prior - std::min(prior, m_Config.guardUs);
        return std::max(lower, missed && (!made || missed < made) ? missed + 1 : 0);
    }

    uint64_t allowedMisses(uint64_t frames) const
    {
        const uint64_t lossPpm = 1000000 - std::min<uint64_t>(m_Config.targetPerMillion, 1000000);
        return frames * lossPpm / 1000000;
    }

    // A refresh of lead is worth keeping while more frames need it than the
    // timing target allows to miss. Release only with half the allowance
    // left, and only after enough evidence to estimate that rate.
    bool canRelease(uint64_t nowUs) const
    {
        if (!m_EvidenceSinceUs || nowUs < m_EvidenceSinceUs ||
                nowUs - m_EvidenceSinceUs < std::min(m_Config.windowUs, MinimumReleaseEvidenceUs) ||
                (m_LastNeededUs && nowUs >= m_LastNeededUs && nowUs - m_LastNeededUs < ReleaseQuietUs))
            return false;
        return m_Totals.needed * 2 <= allowedMisses(m_Totals.frames);
    }

    void record(uint64_t atUs, bool missed, bool needed)
    {
        // Evidence is timestamped by the frame it describes; never let an
        // unknown time expire the history.
        if (!atUs) return;
        const uint64_t tick = atUs / BucketUs;
        const uint64_t windowBuckets = std::clamp<uint64_t>((m_Config.windowUs + BucketUs - 1) / BucketUs, 1, Buckets);
        const auto expire = [this](Bucket& bucket) {
            m_Totals.frames -= bucket.counts.frames;
            m_Totals.missed -= bucket.counts.missed;
            m_Totals.needed -= bucket.counts.needed;
            bucket = Bucket{};
        };
        if (tick != m_LastTick) {
            for (auto& bucket : m_Buckets) {
                if (bucket.counts.frames && (bucket.tick > tick || tick - bucket.tick >= windowBuckets)) expire(bucket);
            }
            m_LastTick = tick;
        }
        auto& bucket = m_Buckets[tick % m_Buckets.size()];
        if (bucket.tick != tick) {
            expire(bucket);
            bucket.tick = tick;
        }
        ++bucket.counts.frames;
        bucket.counts.missed += missed;
        bucket.counts.needed += needed;
        ++m_Totals.frames;
        m_Totals.missed += missed;
        m_Totals.needed += needed;
        if (!m_EvidenceSinceUs) m_EvidenceSinceUs = atUs;
        if (needed) m_LastNeededUs = atUs;
    }

    Config m_Config;
    uint64_t m_PhaseUs = 0, m_PeriodUs = 0;
    size_t m_GridSamples = 0, m_GridOutliers = 0;
    std::array<uint64_t, LeadSamples> m_MadeLeads {};
    std::array<uint64_t, 64> m_MissedLeads {};
    size_t m_MadeCount = 0, m_MissedCount = 0;
    Plan m_Pending;
    bool m_PendingValid = false;
    uint64_t m_LastShownUs = 0, m_LastShownSourceUs = 0, m_LastStandingUs = 0;
    uint64_t m_LastSkippedCadenceUs = 0;
    uint64_t m_LastCadenceUs = 0;
    int64_t m_CadenceRemainder = 0;
    uint64_t m_LastCadenceSubmissionUs = 0;
    int m_LastShownFrameNumber = -1;
    bool m_HaveShown = false, m_ReleasePending = false;
    std::array<Bucket, Buckets> m_Buckets {};
    Counts m_Totals;
    uint64_t m_LastTick = UINT64_MAX;
    uint64_t m_EvidenceSinceUs = 0, m_LastNeededUs = 0;
    Stats m_Stats;
};

}
