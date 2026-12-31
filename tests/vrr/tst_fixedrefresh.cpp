// Fixed-refresh contracts for the shared adaptive buffer.
//
// A fixed-refresh compositor latches the newest (mailbox) or oldest (FIFO)
// submission at a cutoff before each refresh and shows it on that refresh. A
// submission anywhere inside one refresh window therefore reaches the screen
// at the same instant: the compositor absorbs it. Crossing a cutoff costs a
// whole refresh. These scenarios drive the production controller through that
// display, feed back Vulkan presentation reports or DXGI refresh references,
// and compare what reaches the screen with the source cadence.
//
// The comparison policy is the unified buffer as it ran on fixed refresh
// before RefreshSlots: the VRR controller with a synchronized presenter.

#include "vrrproductionsession.h"

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace {

int g_Failures = 0;
int g_Checks = 0;

void check(bool ok, const std::string& name, const char* contract, const char* format, ...)
{
    ++g_Checks;
    if (ok) return;
    ++g_Failures;
    char detail[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(detail, sizeof(detail), format, args);
    va_end(args);
    std::printf("FAIL %s: %s (%s)\n", name.c_str(), contract, detail);
}

struct Rng {
    uint64_t state;
    uint64_t next() { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return state; }
    uint64_t below(uint64_t n) { return n ? next() % n : 0; }
};

constexpr uint64_t kOriginUs = 50000000;
constexpr uint64_t kBaseLatencyUs = 3000;
constexpr int kDisplayHz = 120;
constexpr double kRefreshUs = 1000000.0 / kDisplayHz;
constexpr uint64_t kCutoffLeadUs = 1800;

enum class Queue { Mailbox, Fifo };

struct Input {
    uint64_t readyDelayUs = 0;  // decode completion after the steady pipeline
    uint64_t prepareUs = 1500;  // render preparation
    uint64_t handoffUs = 0;     // worker wake and present-call delay after the target
    uint64_t earlyUs = 0;       // decode completion before the steady pipeline
    bool omitted = false;
    uint32_t extraRtpTicks = 0; // departure from the steady source clock
};

struct Report { uint64_t id = 0, displayUs = 0, observedUs = 0; };

class Display {
public:
    Display(uint64_t phaseUs, Queue queue, int refreshHz) :
        m_PhaseUs(phaseUs), m_Queue(queue), m_PeriodUs(1000000.0 / refreshHz) {}

    uint64_t refreshUs(uint64_t index) const { return m_PhaseUs + uint64_t(std::llround(double(index) * m_PeriodUs)); }

    uint64_t lastRefreshUs(uint64_t nowUs) const
    {
        // A cutoff can already have passed for a refresh still in the future.
        if (!m_Next) return 0;
        const auto last = refreshUs(m_Next - 1);
        if (last <= nowUs) return last;
        return m_Next > 1 ? refreshUs(m_Next - 2) : 0;
    }

    void advance(uint64_t toUs)
    {
        // Each refresh latches what was submitted before its cutoff.
        while (refreshUs(m_Next) <= toUs + kCutoffLeadUs) {
            const uint64_t refresh = refreshUs(m_Next++);
            if (m_Pending.empty()) continue;
            const auto shown = m_Pending.front();
            m_Pending.pop_front();
            m_Shown.push_back({shown.first, refresh});
            m_Reports.push_back({shown.second, refresh, refresh + 300});
        }
    }

    void submit(uint64_t atUs, size_t frame, uint64_t id)
    {
        advance(atUs);
        // A mailbox keeps only the newest image for the next refresh.
        if (m_Queue == Queue::Mailbox && !m_Pending.empty()) {
            ++m_Replaced;
            m_Pending.clear();
        }
        m_Pending.push_back({frame, id});
    }

    std::optional<Report> poll(uint64_t nowUs)
    {
        if (m_Reports.empty() || m_Reports.front().observedUs > nowUs) return std::nullopt;
        const auto report = m_Reports.front();
        m_Reports.pop_front();
        return report;
    }

    const std::vector<std::pair<size_t, uint64_t>>& shown() const { return m_Shown; }
    size_t replaced() const { return m_Replaced; }

private:
    uint64_t m_PhaseUs;
    Queue m_Queue;
    double m_PeriodUs;
    uint64_t m_Next = 0;
    std::deque<std::pair<size_t, uint64_t>> m_Pending;
    std::vector<std::pair<size_t, uint64_t>> m_Shown;
    std::deque<Report> m_Reports;
    size_t m_Replaced = 0;
};

struct Outcome {
    double events = 0, latencyUs = 0, p95LatencyUs = 0, score = 0;
    double dropped = 0;
};

struct FrameResult {
    uint64_t plannedUs = 0, cutoffUs = 0, submissionUs = 0, shownUs = 0;
    uint64_t decodedUs = 0, targetUs = 0;
    bool replacementRequested = false;
};

struct Policy {
    const char* name;
    bool fixedRefresh;
    bool framePacing;
    bool dxgi = false;
};

template<class MakeInput>
Outcome run(const Policy& policy, int latencyMode, Queue queue, uint64_t phaseUs, MakeInput makeInput,
            size_t frames, size_t scoreFrom, double sourceHz = 120.0, int displayHz = kDisplayHz,
            std::vector<FrameResult>* results = nullptr, uint64_t decodeLatencyUs = kBaseLatencyUs)
{
    const int streamHz = int(std::lround(sourceHz));
    auto session = vrrProductionSession(latencyMode, streamHz, displayHz, policy.framePacing);
    session.fixedRefresh = policy.fixedRefresh;
    // Mailbox and FIFO both latch every present; neither is natively scheduled.
    const auto parameters = vrrTimingParametersForSession(session, true, false);
    VrrTimingController controller(session, true, parameters);
    Display display(kOriginUs + decodeLatencyUs + phaseUs, queue, displayHz);
    Rng rng{0x9E3779B97F4A7C15ull ^ (phaseUs * 2654435761ull) ^ uint64_t(latencyMode)};

    std::vector<Input> inputs(frames + 1);
    std::vector<uint64_t> source(frames + 1), decoded(frames + 1);
    for (size_t i = 0; i <= frames; ++i) {
        inputs[i] = makeInput(i, rng);
        source[i] = kOriginUs + uint64_t(std::llround(double(i) * 1000000.0 / sourceHz));
        decoded[i] = source[i] + decodeLatencyUs + inputs[i].readyDelayUs - inputs[i].earlyUs;
    }
    if (results) results->assign(frames, {});
    uint64_t workerFreeUs = 0, nextId = 1;
    for (size_t i = 0; i < frames; ++i) {
        const auto& input = inputs[i];
        if (input.omitted) continue;
        PacedFrame frame(nullptr, int(i), uint32_t(i * (90000 / streamHz) + 0xFFF00000u +
                                                 input.extraRtpTicks), true, decoded[i]);
        uint64_t now = std::max(decoded[i], workerFreeUs);
        const auto d = controller.schedule(frame, now);
        if (results) {
            (*results)[i].plannedUs = d.originalScanoutUs;
            (*results)[i].cutoffUs = d.originalTargetUs;
            (*results)[i].targetUs = d.targetUs;
            (*results)[i].decodedUs = decoded[i];
            (*results)[i].replacementRequested = d.trajectory.resyncRecommended;
        }
        if (d.trajectory.resyncRecommended) {
            const uint64_t waitUs = (((d.replacementWaitUs ? d.replacementWaitUs :
                std::min<uint64_t>(20000, 2 * d.sourcePeriodUs)) + 999) / 1000) * 1000;
            size_t next = i + 1;
            while (next < frames && inputs[next].omitted) ++next;
            if (decoded[next] <= now + waitUs) {
                controller.noteTrajectoryResyncDrop();
                controller.noteSubmission(false, false, 0);
                workerFreeUs = std::max(now, decoded[next]);
                continue;
            }
            now += waitUs;
            controller.noteTrajectoryDeferred();
        }
        const uint64_t ready = std::max(now, d.renderStartUs) + input.prepareUs;
        controller.notePreparationDuration(input.prepareUs, 0, ready);
        controller.noteSchedulerDelays(0, 0, true);
        uint64_t submitUs = std::max(ready, d.targetUs) + input.handoffUs;
        submitUs = std::max(submitUs, controller.earliestSubmissionUs());
        const uint64_t id = nextId++;
        display.submit(submitUs, i, id);
        if (results) (*results)[i].submissionUs = submitUs;
        controller.noteSubmission(true, false, submitUs, submitUs);
        Vrr13::PresentationObservation observation;
        observation.smoothness = controller.smoothnessSample(d);
        observation.submitted = true;
        observation.idValid = true;
        observation.id = id;
        observation.submission = submitUs;
        observation.ready = ready;
        observation.deadline = d.originalScanoutUs;
        observation.observed = submitUs;
        if (policy.dxgi) {
            // SyncQPCTime anchors the grid independently of the present ID.
            observation.dxgi = true;
            observation.sampleTime = display.lastRefreshUs(submitUs);
            observation.sampleValid = observation.sampleTime != 0;
            observation.timeKind = Vrr13::PresentationTimeKind::RefreshReference;
            observation.uncertainty = 50;
        }
        else if (const auto report = display.poll(submitUs)) {
            observation.sampleValid = true;
            observation.sampleId = report->id;
            observation.sampleTime = report->displayUs;
            observation.timeKind = Vrr13::PresentationTimeKind::DisplayEvent;
            observation.uncertainty = 50;
        }
        controller.notePresentation(observation);
        workerFreeUs = submitUs;
    }
    display.advance(workerFreeUs + 100000);

    // What a viewer sees after the warm-up: every shown frame should follow
    // its predecessor by the source interval rounded to whole refreshes.
    std::vector<int64_t> shownAt(frames, -1);
    for (const auto& [frame, at] : display.shown()) {
        shownAt[frame] = int64_t(at);
        if (results) (*results)[frame].shownUs = at;
    }
    Outcome outcome;
    std::vector<uint64_t> latencies;
    size_t previous = SIZE_MAX, dropped = 0;
    for (size_t i = scoreFrom; i < frames; ++i) {
        if (inputs[i].omitted) continue;
        if (shownAt[i] < 0) { ++dropped; continue; }
        latencies.push_back(uint64_t(shownAt[i]) - source[i]);
        if (previous != SIZE_MAX) {
            const double refreshUs = 1000000.0 / displayHz;
            const double sourceSteps = std::max(1.0, std::round(double(source[i] - source[previous]) / refreshUs));
            const double shownSteps = std::round(double(shownAt[i] - shownAt[previous]) / refreshUs);
            outcome.events += (i - previous > 1) || shownSteps != sourceSteps;
        }
        previous = i;
    }
    std::sort(latencies.begin(), latencies.end());
    double total = 0;
    for (auto value : latencies) total += double(value);
    outcome.latencyUs = latencies.empty() ? 0 : total / double(latencies.size());
    outcome.p95LatencyUs = latencies.empty() ? 0 : double(latencies[latencies.size() * 95 / 100]);
    outcome.dropped = double(dropped);
    outcome.score = controller.intervalStats().qualityPercent();
    return outcome;
}

struct Scenario {
    const char* name;
    Input (*make)(size_t frame, Rng& rng);
};

const Scenario kScenarios[] = {
    {"clean", [](size_t, Rng& rng) { return Input{rng.below(300), 1500, 0}; }},
    // Worker wake-up and present-call jitter inside the refresh window. The
    // compositor absorbs it: nothing about it is visible.
    {"handoff-jitter-2.5ms", [](size_t, Rng& rng) { return Input{rng.below(300), 1500, rng.below(2500)}; }},
    // Network and decode delivery jitter, often across a cutoff.
    {"delivery-jitter-4ms", [](size_t, Rng& rng) { return Input{rng.below(4000), 1500, 0}; }},
    // One 4 ms late frame every 5 s.
    {"late-4ms-every-5s", [](size_t i, Rng& rng) {
        return Input{rng.below(300) + (i % 600 == 300 ? 4000 : 0), 1500, 0}; }},
    // A late frame followed by an on-time one: the pair bunches.
    {"bunched-every-0.4s", [](size_t i, Rng& rng) {
        return Input{rng.below(300) + (i % 50 == 25 ? 6000 : 0), 1500, 0}; }},
    // Slow GPU preparation close to a refresh.
    {"slow-preparation", [](size_t, Rng& rng) { return Input{rng.below(300), 5000 + rng.below(2500), 0}; }},
};

struct Summary { Outcome average; double worstEvents = 0; };

template<class MakeInput>
Summary sweep(const Policy& policy, int mode, Queue queue, MakeInput make, double sourceHz = 120.0)
{
    constexpr int kPhases = 8;
    constexpr size_t kFrames = 120 * 60, kFrom = 120 * 20;
    Summary summary;
    for (int phase = 0; phase < kPhases; ++phase) {
        const auto o = run(policy, mode, queue, uint64_t(phase) * 8333 / kPhases, make, kFrames, kFrom, sourceHz);
        summary.average.events += o.events / kPhases;
        summary.average.latencyUs += o.latencyUs / kPhases;
        summary.average.p95LatencyUs += o.p95LatencyUs / kPhases;
        summary.average.score += o.score / kPhases;
        summary.average.dropped += o.dropped / kPhases;
        summary.worstEvents = std::max(summary.worstEvents, o.events);
    }
    return summary;
}

const char* modeName(int mode) { return mode == 0 ? "smooth" : mode == 1 ? "balanced" : "low-latency"; }

void report(const std::string& name, const Summary& s)
{
    std::printf("%-72s events %6.1f (worst %4.0f) drops %5.1f latency %6.0f p95 %6.0f score %7.3f%%\n",
                name.c_str(), s.average.events, s.worstEvents, s.average.dropped,
                s.average.latencyUs, s.average.p95LatencyUs, s.average.score);
}

void testAgainstUnifiedBuffer()
{
    const Policy slotsOn{"refresh-slots/frame-pacing", true, true};
    const Policy slotsOff{"refresh-slots/no-frame-pacing", true, false};
    const Policy unifiedOn{"unified-buffer/frame-pacing", false, true};
    const Policy unifiedOff{"unified-buffer/no-frame-pacing", false, false};
    for (const auto queue : {Queue::Mailbox, Queue::Fifo}) {
        for (int mode : {0, 1, 2}) {
            for (const auto& scenario : kScenarios) {
                const std::string base = std::string(queue == Queue::Mailbox ? "mailbox/" : "fifo/") +
                    modeName(mode) + "/" + scenario.name;
                const auto on = sweep(slotsOn, mode, queue, scenario.make);
                const auto off = sweep(slotsOff, mode, queue, scenario.make);
                const auto oldOn = sweep(unifiedOn, mode, queue, scenario.make);
                const auto oldOff = sweep(unifiedOff, mode, queue, scenario.make);
                report(base + "/" + slotsOn.name, on);
                report(base + "/" + slotsOff.name, off);
                report(base + "/" + unifiedOn.name, oldOn);
                report(base + "/" + unifiedOff.name, oldOff);

                // Point 2: Frame Pacing must not buy latency the compositor
                // would absorb. Against the unified buffer's Frame Pacing it
                // is never slower and never less smooth.
                // Never worse on both: latency it spends must remove
                // disturbances the unified buffer showed.
                check(on.average.latencyUs <= oldOn.average.latencyUs + 250 ||
                      on.average.events + 1.0 < oldOn.average.events, base,
                      "fixed-refresh Frame Pacing spends latency only to remove disturbances",
                      "%.0f us vs %.0f us, %.1f vs %.1f events", on.average.latencyUs, oldOn.average.latencyUs,
                      on.average.events, oldOn.average.events);
                // The timing target bounds visible disturbances. Each event
                // here is at most two scored intervals of 40 seconds.
                const double allowedEvents = 4800.0 * (mode == 0 ? 0.0005 : mode == 1 ? 0.005 : 0.01);
                check(on.average.events <= std::max(allowedEvents, oldOn.average.events), base,
                      "fixed-refresh Frame Pacing keeps disturbances within the timing target",
                      "%.1f events, target allows %.1f", on.average.events, allowedEvents);
                // Point 4: the buffer spends whole refreshes only when they
                // remove disturbances; without Frame Pacing it spends nothing.
                // A FIFO queue keeps a bunched frame's extra refresh, which
                // only Frame Pacing releases; a mailbox replaces it.
                if (queue == Queue::Mailbox)
                    check(off.average.latencyUs <= oldOff.average.latencyUs + 250, base,
                          "without Frame Pacing the buffer adds no latency on fixed refresh",
                          "%.0f us vs %.0f us", off.average.latencyUs, oldOff.average.latencyUs);
                else
                    check(off.average.events <= oldOff.average.events + 1.0, base,
                          "without Frame Pacing a FIFO shows no more disturbances than the unified buffer",
                          "%.1f vs %.1f events", off.average.events, oldOff.average.events);
                // Frame Pacing holds only a frame that would otherwise replace
                // or queue behind its predecessor, and keeps a refresh of lead
                // only while readiness needs it.
                check(on.average.latencyUs <= off.average.latencyUs + kRefreshUs / 2 ||
                      on.average.events + 1.0 < off.average.events, base,
                      "Frame Pacing's extra latency on fixed refresh buys fewer disturbances",
                      "%.0f us vs %.0f us without, %.1f vs %.1f events",
                      on.average.latencyUs, off.average.latencyUs, on.average.events, off.average.events);
                if (std::string(scenario.name) == "clean") {
                    // Point 3: timing the compositor absorbs is not a pacing loss.
                    check(on.average.events == 0, base, "absorbed timing shows nothing on screen",
                          "%.1f events", on.average.events);
                    check(on.average.score >= 99.99, base,
                          "the pacing score does not charge timing the compositor absorbs",
                          "%.3f%%", on.average.score);
                    check(on.average.latencyUs <= double(kBaseLatencyUs) + 1500 + kRefreshUs + kCutoffLeadUs + 300, base,
                          "clean delivery never buys a refresh of latency",
                          "%.0f us", on.average.latencyUs);
                }
                if (std::string(scenario.name) == "handoff-jitter-2.5ms") {
                    // Point 3: handoff jitter the compositor absorbs costs no
                    // score; jitter that crosses a cutoff is a real miss.
                    check(on.average.events > 0 || on.average.score >= 99.99, base,
                          "the pacing score does not charge timing the compositor absorbs",
                          "%.3f%% with %.1f events", on.average.score, on.average.events);
                    check(on.average.score + 1.0 >= oldOn.average.score, base,
                          "the pacing score reflects the screen, not the handoff",
                          "%.3f%% vs unified %.3f%%", on.average.score, oldOn.average.score);
                }
            }
        }
    }
}

void testSourceDrift()
{
    // A host slightly faster or slower than the display must slip a refresh
    // occasionally. Each slip is one disturbance, never a standing burst.
    const Policy slotsOn{"refresh-slots/frame-pacing", true, true};
    for (const auto queue : {Queue::Mailbox, Queue::Fifo}) {
        for (double hz : {120.024, 119.976}) {
            const std::string name = std::string(queue == Queue::Mailbox ? "mailbox" : "fifo") +
                "/balanced/drift-" + (hz > 120 ? "fast" : "slow");
            const auto s = sweep(slotsOn, 1, queue, kScenarios[0].make, hz);
            report(name, s);
            // 200 ppm over 40 scored seconds accrues about one refresh.
            check(s.worstEvents <= 4, name, "source drift costs about one disturbance per slipped refresh",
                  "%.0f events", s.worstEvents);
            check(s.average.latencyUs <= double(kBaseLatencyUs) + 1500 + 2 * kRefreshUs + kCutoffLeadUs, name,
                  "source drift does not accumulate standing latency",
                  "%.0f us", s.average.latencyUs);
        }
    }
}

void testRefreshGrid()
{
    // The grid follows display reports, refines the period and recovers from
    // a phase change; the cutoff lead is bounded by made and missed reports.
    Vrr13::RefreshSlots slots;
    Vrr13::RefreshSlots::Config config;
    config.periodUs = 8333;
    slots.configure(config);
    const double period = 1000000.0 / 119.88;
    for (int i = 0; i < 400; ++i) slots.observeRefresh(1000000 + uint64_t(std::llround(i * period)));
    check(slots.gridValid(), "grid", "refresh reports establish the grid", "invalid");
    check(std::llabs(int64_t(slots.periodUs()) - int64_t(std::llround(period))) <= 2, "grid",
          "the refresh period is learned from reports", "%" PRIu64 " us", slots.periodUs());
    const uint64_t next = slots.refreshAtOrAfter(1000000 + uint64_t(std::llround(500.2 * period)));
    check(std::llabs(int64_t(next) - (1000000 + int64_t(std::llround(501 * period)))) <= 60, "grid",
          "the predicted refresh matches the display", "%" PRIu64, next);
    for (int i = 0; i < 64; ++i) slots.observeRefresh(5000000 + 3000 + uint64_t(std::llround(i * period)));
    const uint64_t shifted = slots.refreshAtOrAfter(5000000 + 3000 + uint64_t(std::llround(70.5 * period)));
    check(std::llabs(int64_t(shifted) - (5000000 + 3000 + int64_t(std::llround(71 * period)))) <= 60, "grid",
          "a new output phase replaces the old grid", "%" PRIu64, shifted);
    check(slots.cutoffLeadUs() == Vrr13::RefreshSlots::DefaultCutoffLeadUs, "grid",
          "without matched reports the cutoff lead is the prior", "%" PRIu64, slots.cutoffLeadUs());
}

void testConsecutiveHalfRefreshCadence()
{
    const Policy paced{"50-on-100", true, true};
    const auto outcome = run(paced, 1, Queue::Fifo, 5208, [](size_t i, Rng&) {
        return Input{i == 45 ? 14000u : i && i % 150 == 0 ? 4000u : 0u};
    }, 7200, 200, 50, 100);
    check(outcome.events == 0 && outcome.dropped == 0 && outcome.score >= 99.5, paced.name,
          "keep 20 ms FIFO intervals with standing lead after warm-up",
          "%.0f uneven intervals, %.0f drops, %.3f%%", outcome.events, outcome.dropped, outcome.score);
}

void testConsecutiveFrames(bool early, uint64_t handoffUs = 0)
{
    const Policy paced{"60-on-120", true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, 8000, [early, handoffUs](size_t i, Rng&) {
        Input input;
        if (early && i == 180) {
            input.earlyUs = 7000;
            input.handoffUs = handoffUs;
        }
        return input;
    }, 192, 175, 60, 120, &results, 10000);
    check(outcome.events == 0 && outcome.dropped == 0 && !results[181].replacementRequested,
          paced.name, "preserve two-refresh intervals and submit frame 181 without waiting for a replacement",
          "%.0f uneven intervals, %.0f drops, replacement %d",
          outcome.events, outcome.dropped, int(results[181].replacementRequested));
    if (handoffUs) {
        const auto leadUs = int64_t(results[180].shownUs) - int64_t(results[180].submissionUs);
        check(leadUs > int64_t(kCutoffLeadUs) && leadUs < int64_t(Vrr13::RefreshSlots::DefaultCutoffLeadUs),
              paced.name, "exercise a submission accepted inside the modeled cutoff", "%" PRId64 " us", leadUs);
    }
}

void testFractionalCadence(int sourceHz, int displayHz, uint64_t phaseUs)
{
    const Policy paced{"clean fixed-refresh cadence", true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, phaseUs, [](size_t, Rng&) { return Input{}; },
                             360, 0, sourceHz, displayHz, &results);
    uint64_t maxResidenceUs = 0;
    for (const auto& frame : results) {
        if (frame.submissionUs)
            maxResidenceUs = std::max(maxResidenceUs, frame.submissionUs - frame.decodedUs);
    }
    const uint64_t periodUs = 1000000 / sourceHz;
    check(outcome.dropped == 0 && maxResidenceUs < periodUs, paced.name,
          "present all frames without accumulating a source interval of worker residence",
          "%.0f drops, max residence %" PRIu64 " us", outcome.dropped, maxResidenceUs);
    const auto elapsed = int64_t(results[359].shownUs) - int64_t(results[59].shownUs);
    check(results[59].shownUs && results[359].shownUs &&
          std::llabs(elapsed - 300000000 / sourceHz) <= 1000000 / displayHz,
          paced.name, "keep the average incoming rate across 300 frames", "%" PRId64 " us", elapsed);
}

void testReadinessOnFractionalCadence(uint64_t phaseUs)
{
    const Policy paced{"50-on-60", true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, phaseUs, [](size_t, Rng&) { return Input{}; },
                             720, 0, 50, 60, &results);
    uint64_t maxSpacingUs = 0;
    uint64_t maxResidenceUs = 0;
    size_t replacements = 0;
    uint64_t previousShownUs = 0;
    for (const auto& frame : results) {
        replacements += frame.replacementRequested;
        if (frame.submissionUs)
            maxResidenceUs = std::max(maxResidenceUs, frame.submissionUs - frame.decodedUs);
        if (frame.shownUs) {
            if (previousShownUs)
                maxSpacingUs = std::max(maxSpacingUs, frame.shownUs - previousShownUs);
            previousShownUs = frame.shownUs;
        }
    }
    check(outcome.dropped == 0 && maxSpacingUs <= 33334 && maxResidenceUs < 20000 && replacements == 0,
          paced.name, "keep clean fractional delivery within two refreshes without release",
          "%.0f drops, spacing %" PRIu64 ", residence %" PRIu64 ", %zu replacement requests",
          outcome.dropped, maxSpacingUs, maxResidenceUs, replacements);
}

void testReadinessAtCutoff(uint64_t decodeDelayUs)
{
    const Policy paced{"60-on-120/readiness", true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, 5800, [decodeDelayUs](size_t i, Rng&) {
        return Input{i == 45 ? decodeDelayUs : 0};
    }, 192, 40, 60, 120, &results);
    check(outcome.events == 0 && outcome.dropped == 0 &&
          results[45].shownUs - results[44].shownUs == 16667 &&
          results[46].shownUs - results[45].shownUs == 16667,
          paced.name, "keep two-refresh spacing when delayed preparation still makes the cutoff",
          "%.0f uneven intervals, %.0f drops, display times %" PRIu64 "/%" PRIu64 "/%" PRIu64,
          outcome.events, outcome.dropped, results[44].shownUs, results[45].shownUs, results[46].shownUs);
}

void testRecurringHandoff(int sourceHz, int displayHz, uint64_t phaseUs, size_t first,
                          uint64_t handoffUs, bool missesCutoff)
{
    const Policy paced{"recurring FIFO handoff", true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, phaseUs, [first, handoffUs](size_t i, Rng&) {
        Input input;
        if (i >= first && (i - first) % 150 == 0) input.handoffUs = handoffUs;
        return input;
    }, 600, first - 1, sourceHz, displayHz, &results);
    const uint64_t nextIntervalUs = results[first + 1].shownUs - results[first].shownUs;
    const uint64_t regularIntervalUs = (1000000 + sourceHz / 2) / sourceHz;
    const uint64_t missedRefreshUs = results[first - 1].shownUs + regularIntervalUs;
    const int64_t actualLeadUs = int64_t(missedRefreshUs) - int64_t(results[first].submissionUs);
    check((actualLeadUs < int64_t(kCutoffLeadUs)) == missesCutoff &&
          outcome.events == (missesCutoff ? 1 : 0) && outcome.dropped == 0 &&
          std::llabs(int64_t(nextIntervalUs) - int64_t(regularIntervalUs)) <= 1,
          paced.name, "retain two-refresh spacing after the first genuine miss",
          "lead %" PRId64 ", next interval %" PRIu64 ", %.0f uneven intervals, %.0f drops",
          actualLeadUs, nextIntervalUs, outcome.events, outcome.dropped);
}

void testDxgiCutoffHold()
{
    // A 1.9 ms lead fits between the two cutoff estimates. Without a
    // matched report the worker still waits out the later occupied slot.
    const Policy paced{"60-on-60/DXGI cutoff hold", true, true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, 9000, [](size_t i, Rng&) {
        Input input;
        if (i == 180) input.handoffUs = 5600;
        return input;
    }, 192, 175, 60, 60, &results);
    const auto& previous = results[180];
    const auto& next = results[181];
    check(previous.submissionUs > previous.cutoffUs && previous.shownUs < next.targetUs &&
          next.targetUs > next.decodedUs && next.submissionUs <= next.cutoffUs &&
          std::llabs(int64_t(next.plannedUs) - int64_t(next.shownUs)) < 100 &&
          outcome.dropped == 0, paced.name, "assign a reachable cutoff after the occupancy hold",
          "target %" PRIu64 ", cutoff %" PRIu64 ", planned %" PRIu64 ", shown %" PRIu64,
          next.targetUs, next.cutoffUs, next.plannedUs, next.shownUs);
}

void testDxgiLeadRecovery(int sourceHz, uint64_t phaseUs, uint64_t delayUs)
{
    // One delayed decode misses a refresh. The next source frame is too
    // far away to replace it, but there is a free refresh between frames
    // once the timing history allows the worker to shed the extra lead.
    const Policy paced{"DXGI double refresh recovery", true, true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, phaseUs, [delayUs](size_t i, Rng&) {
        return Input{i == 180 ? delayUs : 0};
    }, 1800, 150, sourceHz, sourceHz * 2, &results);
    const auto& late = results[180];
    const auto& last = results.back();
    check(late.submissionUs && late.submissionUs <= late.cutoffUs &&
          std::llabs(int64_t(late.shownUs) - int64_t(late.plannedUs)) < 100,
          paced.name, "make the first available refresh after a delayed decode",
          "%d FPS, submitted %" PRIu64 ", cutoff %" PRIu64, sourceHz, late.submissionUs, late.cutoffUs);
    check(outcome.events == 2 && outcome.dropped == 0 && last.shownUs == last.decodedUs + phaseUs,
          paced.name, "recover the original phase with one long and one short interval and no drops",
          "%d FPS, %.0f uneven intervals, %.0f drops, final delay %" PRIu64,
          sourceHz, outcome.events, outcome.dropped, last.shownUs - last.decodedUs);
}

void testDxgiFractionalRecovery(int sourceHz, int displayHz, uint64_t phaseUs, uint64_t delayUs)
{
    // Five source frames span six refreshes. A delayed frame and its
    // successor compete for one slot, but both fit before the next gap.
    const Policy paced{"DXGI fractional recovery", true, true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, phaseUs, [delayUs](size_t i, Rng&) {
        return Input{i == 300 ? delayUs : 0};
    }, 430, 250, sourceHz, displayHz, &results);
    const auto& late = results[300];
    const auto& next = results[301];
    const auto period = 1000000 / displayHz;
    check(!late.replacementRequested && late.submissionUs && late.submissionUs <= late.cutoffUs &&
          late.shownUs && std::llabs(int64_t(next.shownUs) - int64_t(late.shownUs) - period) <= 1 &&
          results[302].shownUs - results[297].shownUs == 6000000u / displayHz &&
          outcome.dropped == 0, paced.name, "show both frames and recover within one cadence cycle",
          "%d FPS on %d Hz, replacement %d, %.0f drops, display times %" PRIu64 "/%" PRIu64,
          sourceHz, displayHz, int(late.replacementRequested), outcome.dropped, late.shownUs, next.shownUs);
}

void testHighRefreshCutoff()
{
    // At 400 Hz the half-period limit puts the planning cutoff closer to
    // the refresh than the default 2 ms prior, even without matched reports.
    Vrr13::RefreshSlots slots;
    Vrr13::RefreshSlots::Config config;
    config.periodUs = 2500;
    config.nominalRefreshHz = 400;
    slots.configure(config);
    for (size_t i = 0; i < Vrr13::RefreshSlots::GridSamplesRequired; ++i)
        slots.observeRefresh(1000000 + i * config.periodUs);

    const uint64_t ready = 1100000 - 2000;
    const auto first = slots.plan(ready, ready, ready, 0, false, 10000);
    const auto submitted = first.cutoffUs - config.guardUs;
    const auto shown = slots.observeSubmission(true, submitted, ready, submitted);
    const auto next = slots.plan(ready + 10000, ready + 10000, ready + 10000, 1, false, 10000);
    check(shown == first.refreshUs && next.refreshUs == shown + 10000,
          "100-on-400", "a submission before the planning cutoff must not slip the next frame",
          "planned interval %" PRIu64, next.refreshUs - shown);
}

void testMatchedCutoffFeedback(bool missed)
{
    Vrr13::RefreshSlots slots;
    Vrr13::RefreshSlots::Config config;
    config.periodUs = 10000;
    config.nominalRefreshHz = 100;
    slots.configure(config);
    const uint64_t period = config.periodUs;
    const uint64_t first = 1100000;
    for (size_t i = 0; i < Vrr13::RefreshSlots::GridSamplesRequired; ++i)
        slots.observeRefresh(1000000 + i * period);

    const uint64_t firstReady = first - 4000;
    slots.plan(firstReady, first, firstReady, 0);
    slots.observeSubmission(true, firstReady, firstReady, firstReady);
    const uint64_t intended = first + 2 * period;
    const uint64_t ready = intended - 4000;
    const uint64_t submitted = intended - 1900;
    slots.plan(ready, intended, ready, 1);
    slots.observeSubmission(true, submitted, ready, submitted);

    // The same handoff is ambiguous until the matched report identifies
    // whether the first possible refresh was empty.
    const uint64_t displayed = intended + (missed ? period : 0);
    slots.observeRefresh(displayed);
    slots.observePresented(submitted, displayed, first);
    const auto next = slots.plan(intended + 2 * period - 4000, intended + 2 * period, displayed, 2);
    check(next.refreshUs == displayed + 2 * period &&
          next.holdUntilUs == displayed + period + config.guardUs,
          "matched cutoff report", "use the reported display slot as the next cadence anchor",
          "missed %d, hold %" PRIu64 ", planned %" PRIu64, int(missed), next.holdUntilUs, next.refreshUs);
}

void testLongIntegralCadence(int sourceHz, int displayHz, uint64_t phaseUs, size_t frames, bool dxgi = false)
{
    const Policy paced{"long exact-ratio FIFO", true, true, dxgi};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, phaseUs, [](size_t, Rng&) { return Input{}; },
                             frames, 0, sourceHz, displayHz, &results);
    const auto replacements = std::count_if(results.begin(), results.end(), [](const FrameResult& frame) {
        return frame.replacementRequested;
    });
    check(outcome.events == 0 && outcome.dropped == 0 && replacements == 0,
          paced.name, "keep the exact refresh ratio without drift or release",
          "%d on %d Hz, %.0f uneven intervals, %.0f drops, %td replacement requests",
          sourceHz, displayHz, outcome.events, outcome.dropped, replacements);
}

void testTimestampDeparture(uint32_t extraRtpTicks)
{
    const Policy paced{"60-on-60/RTP departure", true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, 9000, [extraRtpTicks](size_t i, Rng&) {
        Input input;
        if (i == 60) input.extraRtpTicks = extraRtpTicks;
        return input;
    }, 150, 0, 60, 60, &results);
    const auto& outlier = results[60];
    const auto& returned = results[61];
    check(outcome.dropped == 0 && !outlier.replacementRequested &&
          outlier.targetUs <= outlier.decodedUs + 16667 &&
          outlier.submissionUs < returned.decodedUs &&
          returned.submissionUs < results[62].decodedUs, paced.name,
          "submit the outlier within one slot and process the very next frame",
          "%.0f drops, target %" PRIu64 ", submitted %" PRIu64 ", returning decode %" PRIu64,
          outcome.dropped, outlier.targetUs, outlier.submissionUs, returned.decodedUs);
}

void testDxgiVariableCadence(size_t halfCycle, uint32_t stepTicks)
{
    // The host alternates slower and faster runs, averaging exactly 60 FPS.
    // Move decode completion with the RTP clock so delivery adds no jitter.
    const Policy paced{"60-on-60/DXGI variable source", true, true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, 9000, [=](size_t i, Rng&) {
        const auto phase = i % (2 * halfCycle);
        Input input;
        input.extraRtpTicks = uint32_t(std::min(phase, 2 * halfCycle - phase)) * stepTicks;
        input.readyDelayUs = input.extraRtpTicks * 100 / 9;
        return input;
    }, 1800, 60, 60, 60, &results);
    uint64_t maxResidenceUs = 0;
    for (const auto& frame : results) {
        if (frame.submissionUs)
            maxResidenceUs = std::max(maxResidenceUs, frame.submissionUs - frame.decodedUs);
    }
    check(outcome.dropped == 0 && maxResidenceUs < 33334, paced.name,
          "stay within the worker's two-frame age allowance across repeated source cycles",
          "half-cycle %zu, %.0f drops, max residence %" PRIu64 " us",
          halfCycle, outcome.dropped, maxResidenceUs);
}

void testDxgiRecurringDiscontinuity(bool irregular)
{
    // A cycle of 30 ms, 3 1/3 ms, 16 2/3 ms restarts the cadence fit
    // every three frames. Varying the offset also exercises fits just
    // below 60 FPS. Decode follows RTP and the average stays at 60 FPS.
    const Policy paced{irregular ? "DXGI variable offsets" : "DXGI recurring discontinuity", true, true, true};
    std::vector<FrameResult> results;
    const auto outcome = run(paced, 1, Queue::Fifo, irregular ? 13000 : 2000, [irregular](size_t i, Rng& rng) {
        Input input;
        input.extraRtpTicks = irregular ? uint32_t(rng.below(1400)) : (i % 3 == 0 ? 1200 : 0);
        input.readyDelayUs = input.extraRtpTicks * 100 / 9;
        return input;
    }, 1800, 60, 60, 60, &results);
    uint64_t maxResidenceUs = 0;
    for (const auto& frame : results) {
        if (frame.submissionUs)
            maxResidenceUs = std::max(maxResidenceUs, frame.submissionUs - frame.decodedUs);
    }
    check(outcome.dropped == 0 && outcome.events == 0 && maxResidenceUs < 33334, paced.name,
          "show each frame on a consecutive refresh without building a worker backlog",
          "%.0f drops, %.0f uneven intervals, max residence %" PRIu64 " us",
          outcome.dropped, outcome.events, maxResidenceUs);
}

void testReturnAfterSourceGap(bool twoEarly = false, bool dxgi = false)
{
    const Policy paced{"60-on-60/source-gap", true, true, dxgi};
    std::vector<FrameResult> results;
    const size_t normalFrame = twoEarly ? 182 : 181;
    const uint64_t decodeLatencyUs = 40000;
    const auto outcome = run(paced, 1, Queue::Fifo, 9000, [twoEarly, normalFrame](size_t i, Rng&) {
        Input input;
        input.omitted = i == 179;
        if (i == 180) input.earlyUs = twoEarly ? 22000 : 15500;
        if (twoEarly && i == 181) input.earlyUs = 15500;
        if (i == normalFrame + 1) input.earlyUs = 2000;
        return input;
    }, 192, 0, 60, 60, &results, decodeLatencyUs);
    const auto& survivor = results[180];
    const auto& next = results[normalFrame];
    const uint64_t successorDecodedUs = results[normalFrame + 1].decodedUs;
    check(survivor.plannedUs - results[178].plannedUs <= 16668 &&
          survivor.shownUs - results[178].shownUs <= 16668, paced.name,
          "use the next refresh after a skipped frame", "planned gap %" PRIu64 ", shown gap %" PRIu64,
          survivor.plannedUs - results[178].plannedUs, survivor.shownUs - results[178].shownUs);
    check(outcome.dropped == 0 && !next.replacementRequested && next.submissionUs &&
          next.submissionUs <= next.cutoffUs && successorDecodedUs > next.cutoffUs,
          paced.name, "submit the normal-phase frame before its cutoff despite a too-late successor",
          "frame %zu, %.0f drops, replacement %d, submission %" PRIu64 ", cutoff %" PRIu64 ", successor %" PRIu64,
          normalFrame, outcome.dropped, int(next.replacementRequested), next.submissionUs, next.cutoffUs,
          successorDecodedUs);
}

void testQueueEvictionGap(Vrr13::RefreshSlots::CadencePolicy policy)
{
    // A 60 Hz stream has a ready successor after the worker evicts two
    // queued frames. Its source time advances three frames, but the display
    // can take it on the next refresh.
    Vrr13::RefreshSlots slots;
    Vrr13::RefreshSlots::Config config;
    config.periodUs = 16667;
    config.targetPerMillion = 995000;
    config.windowUs = 120000000;
    config.guardUs = 500;
    config.cadencePolicy = policy;
    slots.configure(config);
    const uint64_t period = config.periodUs;
    uint64_t refresh = 1000000;
    for (size_t i = 0; i < Vrr13::RefreshSlots::GridSamplesRequired; ++i, refresh += period)
        slots.observeRefresh(refresh);

    uint64_t source = refresh - 4 * period;
    // Collect enough clean evidence that the planner could release lead.
    for (int i = 0; i < 132; ++i, refresh += period, source += period) {
        const uint64_t ready = refresh - 4000;
        slots.plan(ready, source, ready, i);
        slots.observeSubmission(true, ready, ready, ready);
    }

    source += 2 * period;
    const uint64_t ready = refresh - 4000;
    const bool preserveSourceGaps = policy == Vrr13::RefreshSlots::CadencePolicy::PreserveSourceGaps;
    const char* scenario = preserveSourceGaps ? "queue-eviction/legacy-replay" : "queue-eviction";
    const uint64_t expectedRefresh = preserveSourceGaps ? refresh + 2 * period : refresh;
    const auto expectedRelease = preserveSourceGaps ?
        Vrr13::RefreshSlots::Release::Lead : Vrr13::RefreshSlots::Release::None;
    const auto plan = slots.plan(ready, source, ready, 134);
    check(plan.valid && plan.refreshUs == expectedRefresh, scenario, "plan the expected refresh",
          "planned %" PRIu64 ", expected %" PRIu64, plan.refreshUs, expectedRefresh);
    check(plan.release == expectedRelease, scenario, "use the expected release policy",
          "release %d, expected %d", int(plan.release), int(expectedRelease));
    const uint64_t shown = slots.observeSubmission(true, ready, ready, ready);
    check(shown == expectedRefresh, scenario, "the submission occupies the expected refresh",
          "modeled %" PRIu64 ", expected %" PRIu64, shown, expectedRefresh);

    const uint64_t nextReady = ready + 50;
    const auto next = slots.plan(nextReady, source + period, nextReady, 135);
    check(next.holdUntilUs == expectedRefresh + config.guardUs, scenario,
          "hold the successor only until the occupied refresh passes",
          "hold %" PRIu64 ", expected %" PRIu64, next.holdUntilUs, expectedRefresh + config.guardUs);

    if (!preserveSourceGaps) {
        // Even the original cadence was missed: the early survivor must not
        // hide a genuine late frame from the replacement policy.
        const uint64_t lateReady = refresh + 4 * period - 1000;
        const auto late = slots.plan(lateReady, source + period, lateReady, 135);
        check(late.release == Vrr13::RefreshSlots::Release::Late && late.replacementWaitUs > 0,
              scenario, "recognize a successor that missed even the original cadence",
              "release %d, wait %" PRIu64, int(late.release), late.replacementWaitUs);
    }
}

} // namespace

int main(int argc, char** argv)
{
    const struct { const char* name; void (*run)(); } tests[] = {
        {"refresh-grid", testRefreshGrid},
        {"eviction-boundary", [] {
            using Policy = Vrr13::RefreshSlots::CadencePolicy;
            testQueueEvictionGap(Policy::ConfirmedOccupancy);
            testQueueEvictionGap(Policy::TrackSourcePhase);
            testQueueEvictionGap(Policy::SkippedFrames);
            testQueueEvictionGap(Policy::PreserveSourceGaps);
        }},
        {"standing-lead", testConsecutiveHalfRefreshCadence},
        {"early-frame", [] { testConsecutiveFrames(true); }},
        // The early frame waits for the preceding refresh plus the 250 us
        // guard. A 6.2 ms handoff then leaves about 1.9 ms until scanout.
        {"early-handoff", [] { testConsecutiveFrames(true, 6200); }},
        {"healthy-control", [] { testConsecutiveFrames(false); }},
        {"source-gap", [] { testReturnAfterSourceGap(); }},
        {"extended-source-gap", [] { testReturnAfterSourceGap(true); }},
        {"dxgi-source-gap", [] { testReturnAfterSourceGap(true, true); }},
        {"dxgi-cutoff-hold", testDxgiCutoffHold},
        {"high-refresh-cutoff", testHighRefreshCutoff},
        {"dxgi-lead-recovery", [] {
            testDxgiLeadRecovery(30, 4300, 9000);
            testDxgiLeadRecovery(60, 4000, 5000);
        }},
        {"dxgi-fractional-recovery", [] {
            testDxgiFractionalRecovery(50, 60, 9000, 7000);
            testDxgiFractionalRecovery(100, 120, 6000, 3500);
        }},
        {"dxgi-60hz", [] { testLongIntegralCadence(60, 60, 9000, 60000, true); }},
        {"dxgi-discontinuity", [] {
            testDxgiRecurringDiscontinuity(false);
            testDxgiRecurringDiscontinuity(true);
        }},
        {"dxgi-variable", [] {
            testDxgiVariableCadence(1, 900);
            testDxgiVariableCadence(4, 450);
        }},
        {"fractional", [] { testFractionalCadence(60, 100, 8000); }},
        {"fractional-phase", [] { testFractionalCadence(60, 100, 3000); }},
        {"integer-control", [] { testFractionalCadence(50, 100, 8000); }},
        {"fractional-readiness", [] { testReadinessOnFractionalCadence(10000); }},
        {"fractional-readiness-control", [] { testReadinessOnFractionalCadence(8000); }},
        {"readiness-at-cutoff", [] { testReadinessAtCutoff(2200); }},
        {"readiness-before-cutoff", [] { testReadinessAtCutoff(2000); }},
        {"recurring-miss", [] { testRecurringHandoff(50, 100, 5208, 45, 2000, true); }},
        {"recurring-miss-high-refresh", [] { testRecurringHandoff(60, 120, 5800, 180, 2600, true); }},
        {"recurring-miss-control", [] { testRecurringHandoff(50, 100, 5208, 45, 1800, false); }},
        {"recurring-miss-boundary", [] {
            testRecurringHandoff(60, 120, 5800, 180, 2400, false);
            testMatchedCutoffFeedback(false);
            testMatchedCutoffFeedback(true);
        }},
        {"long-matched-rate", [] { testLongIntegralCadence(120, 120, 5800, 12600); }},
        {"long-matched-rate-alternate-phase", [] { testLongIntegralCadence(120, 120, 5208, 13200); }},
        {"long-double-refresh", [] { testLongIntegralCadence(60, 120, 8000, 10800); }},
        {"long-integer-period", [] { testLongIntegralCadence(50, 100, 5208, 6000); }},
        {"rtp-departure", [] { testTimestampDeparture(36000); }},
        {"rtp-control", [] { testTimestampDeparture(0); }},
        {"rtp-rebase", [] { testTimestampDeparture(99000); }},
        {"unified-buffer", testAgainstUnifiedBuffer},
        {"source-drift", testSourceDrift},
    };
    for (const auto& test : tests) {
        if (argc == 1 || (argc == 2 && std::string(argv[1]) == test.name)) test.run();
    }
    if (!g_Checks) return 2;
    std::printf("Fixed-refresh contracts: %d checks, %d failed\n", g_Checks, g_Failures);
    return g_Failures ? 1 : 0;
}
