// Scheduled VRR on an independent, virtual 90 kHz source clock. Deadlines,
// native submission and the modeled display event are distinct observations.
#include "vrrproductionsession.h"

#include <algorithm>
#include <array>
#include "assertions.h"
#include <cmath>
#include <cstdio>
#include <deque>
#include <random>

namespace {
using Us = uint64_t;
constexpr Us Second = 1000000, Origin = 10 * Second, Period = Second / 120;
constexpr unsigned Fps = 116;
unsigned failures = 0;

void check(bool pass, const char* what)
{
    if (pass) return;
    std::fprintf(stderr, "FAIL %s\n", what);
    ++failures;
}

VrrSessionConfig session(bool smooth, int mode, int fps = Fps)
{
    // Match M7's nine-leg sweep: Smooth's recovery timing, an explicit
    // one-frame budget and a ten-second quality window. The 116/120 runs
    // use all three actual M6 presets.
    auto config = vrrProductionSession(mode, fps, 120, smooth);
    config.allowTearing = false;
    if (fps == 120) config.timingOptions = {1000, 9950, 10, 500};
    return vrrProductionInputConfig(config);
}

struct Stream {
    explicit Stream(const VrrSessionConfig& config) :
        controller(config, true, vrrTimingParametersForSession(config, true, true)) {}

    VrrTimingController controller;
    VrrTimingDecision decision{};
    struct Flip { Us id, at; };
    std::deque<Flip> events;
    Us flip = 0, available = 0, accepted = 0;
    unsigned holds = 0;

    void feedback(Us now, Us delay)
    {
        while (!events.empty() && events.front().at + delay <= now) {
            const auto event = events.front();
            events.pop_front();
            Vrr13::PresentationObservation o{};
            o.sampleValid = true;
            o.timeKind = Vrr13::PresentationTimeKind::DisplayEvent;
            o.sampleId = event.id;
            o.sampleTime = event.at;
            o.observed = now;
            controller.notePresentation(o);
        }
    }

    void submit(unsigned i, Us ready,
                Us submitted, Us upload, bool early, Us slip)
    {
        accepted = std::max(submitted, decision.targetUs);
        controller.noteSubmission(true, false, accepted, submitted);
        Vrr13::PresentationObservation o{};
        o.smoothness = controller.smoothnessSample(decision);
        o.smoothness.compositionTargetUs = decision.targetUs;
        o.idValid = o.submitted = true;
        o.id = i + 1;
        o.submission = submitted;
        o.ready = ready;
        o.deadline = decision.originalScanoutUs;
        o.observed = submitted;
        controller.notePresentation(o);
        available = submitted + 780;
        flip = std::max({early ? 0 : decision.targetUs, submitted + upload, flip + Period}) + slip;
        events.push_back({o.id, flip});
        assert(decision.playoutDelayUs <= decision.playoutDelayMaximumUs);
    }

    void frame(unsigned i, Us at, Us delay, Us wake, Us setup, Us upload,
               bool early, Us slip = 0, Us delivery = 0, bool forceLate = false)
    {
        const auto slot = Origin + at;
        const auto arrival = slot + 3000 + delivery;
        const auto start = std::max(available, arrival + 100);
        const auto decoded = start + 3900;
        // The M6 worker cannot dequeue until the previous accepted target.
        const auto planAt = std::max(decoded + 25, accepted);
        const auto ready = planAt + 275;
        // Composition exposes the latest display before planning, then
        // emits the same event through the normal post-Present ID match.
        const auto previous = flip && flip + delay <= planAt ? flip : 0;
        PacedFrame f(nullptr, int(i), uint32_t(0xffff0000ULL + (at * 9 + 50) / 100), true, decoded);
        f.setDeliveryTimeline(slot, arrival, start);
        f.setDecoderOutputComplete(true);
        decision = controller.schedule(f, planAt, previous);
        assert(decision.targetUs >= planAt && decision.targetUs <= ready + 40000);
        controller.notePreparationDuration(ready - planAt, 0, ready);
        const auto hold = controller.compositionHandoff(decision, ready, f.decoderQueueUs());
        holds += hold.releaseUs != 0;
        auto now = ready;
        if (hold.releaseUs > ready + hold.fineUs) now = hold.releaseUs - hold.fineUs + wake;
        now += setup;
        const auto submitted = forceLate ? std::max(now, decision.targetUs - 1300) :
            hold.finish([&] { return now; }, [&] { now = hold.releaseUs; });
        submit(i, ready, submitted, upload, early, slip);
        feedback(submitted, delay);
        assert(events.size() <= 4);
    }
};

enum class Output { Scheduled, Early, VariableUpload };

void noise(bool smooth, int mode, Us delay, Output path, unsigned seed = 214)
{
    constexpr unsigned warm = 30 * Fps, stop = warm + 23 * Fps;
    const bool early = path != Output::Scheduled;
    const Us spread = path == Output::Early ? 50 : 250;
    Stream s(session(smooth, mode));
    std::mt19937 rng(seed);
    Us lastGap = 0, jerk = 0, peak = 0, tail = 0;
    Us reference = 0, priorRefGap = 0, referenceJerk = 0;
    unsigned intervals = 0, fast = 0, slow = 0, referenceFast = 0;
    for (unsigned i = 0; i < stop + 2 * Fps; ++i) {
        const bool noisy = i >= warm && i < stop;
        const Us at = Us(i) * Second / Fps + (noisy && i % 2 ? 420 : 0);
        const Us delivery = noisy ? rng() % 250 : (i * 137) % 300;
        const Us wake = noisy ? rng() % 550 : 280;
        const Us upload = noisy ? 1390 - spread / 2 + rng() % spread : 1390;
        const Us prev = s.flip;
        s.frame(i, at, delay, wake, 3 + i * 137 % 28, upload, early, 0, delivery);
        const auto gap = s.flip - prev;
        // Identical GPU cost at perfectly regular 116 FPS submissions.
        const auto ideal = Origin + Us(i) * Second / Fps + upload;
        const auto refGap = ideal - reference;
        if (noisy) peak = std::max(peak, s.flip - (Origin + at));
        if (noisy && i >= warm + Fps) {
            ++intervals;
            fast += gap * 235 <= 2 * Second;
            slow += gap * 221 > 2 * Second;
            jerk += std::max(gap, lastGap) - std::min(gap, lastGap);
            referenceFast += refGap * 235 <= 2 * Second;
            referenceJerk += std::max(refGap, priorRefGap) - std::min(refGap, priorRefGap);
        }
        if (i >= stop + Fps) tail = std::max(tail, s.flip - (Origin + at));
        reference = ideal;
        lastGap = gap;
        priorRefGap = refGap;
    }
    std::printf("noise judder=%d mode=%d delay=%u path=%d slow/fast=%u/%u of %u jerk=%.1f ref=%u/%.1f "
                "peak/tail=%u/%u holds=%u score=%.4f seed=%u\n", smooth, mode, unsigned(delay), int(path),
                slow, fast, intervals, double(jerk)/intervals, referenceFast, double(referenceJerk)/intervals,
                unsigned(peak), unsigned(tail), s.holds, s.controller.intervalStats().qualityPercent(), seed);
    if (path == Output::VariableUpload) {
        check(!slow && fast * 100 <= referenceFast * 105 && jerk * 100 <= referenceJerk * 105,
              "early output amplified upload variation");
    } else {
        check(!slow && !fast && jerk <= 100 * intervals, "420 us source jitter");
    }
    check(bool(s.holds) == early, "independent flip qualification");
    check(peak <= 10000 && tail <= 9500, "noise retained delay");
    // A uniform output intentionally differs from the noisy sender by
    // 420 us during 23 of 55 seconds. Keep measuring the selected band.
    const auto stats = s.controller.intervalStats();
    const auto options = VrrTimingOptions::preset(mode);
    const auto referenceLoss = std::max(0, 420 - options.toleranceUs) * Fps * 23 / 55;
    const auto minimumScore = referenceLoss ? 1000000 - referenceLoss - 1000 :
        s.controller.parameters().playoutOnTimeTargetPerMillion;
    check(stats.toleranceUs == Us(options.toleranceUs) && stats.evaluatedUs >= 50 * Second &&
          stats.qualityPercent() * 10000 >= minimumScore, "source timing score");
}

void burst(bool smooth, int mode, Us delay, Us wake, Us lateFlip)
{
    constexpr unsigned warm = 30 * Fps, end = warm + 60 * Fps, resume = end + 5 * 120;
    Stream s(session(smooth, mode));
    std::array<Us, 12> history{};
    Us steady = 0, peak = 0, tail = 0;
    unsigned fast = 0, windows = 0, missed = 0;
    for (unsigned i = 0; i < resume + 20 * Fps; ++i) {
        Us at = Us(std::min(i, end)) * Second / Fps;
        if (i >= warm && i < end) {
            // The 4, 8 and 12 faster gaps each have matching slower gaps.
            const auto phase = (i - warm) % 58;
            const auto width = 4 + 4 * ((i - warm) / 58 % 3);
            if (phase < 2 * width) at -= 285 * std::min(phase, 2 * width - phase);
        }
        if (i >= end) at += Us(std::min(i, resume) - end) * Second / 120;
        if (i >= resume) at += Us(i - resume) * Second / Fps;
        const bool slip = i >= warm && i < end && (i - warm) % (3 * 58) == 58 + 3;
        const Us previous = s.flip;
        // Qualify with actual early events, then honour the requested target.
        s.frame(i, at, delay, wake, 10, 1390, i < Fps, slip ? lateFlip : 0, i * 137 % 300);
        const Us latency = s.flip - (Origin + at);
        if (i >= warm - Fps && i < warm) steady = std::max(steady, latency);
        if (i >= warm && i < end) {
            fast += (s.flip - previous) * 235 <= 2 * Second;
            windows += (s.flip - history[i % history.size()]) * 235 <= 2 * history.size() * Second;
        }
        if (i >= end + 120 && i < resume) missed += s.flip - previous > Period + 20;
        if (i >= warm) peak = std::max(peak, latency);
        if (i >= resume + Fps) tail = std::max(tail, latency);
        history[i % history.size()] = s.flip;
    }
    std::printf("burst judder=%d mode=%d delay=%u wake=%u late=%u fast/windows=%u/%u of %u "
                "latency=%u/%u/%u missed=%u holds=%u score=%.4f\n", smooth, mode, unsigned(delay),
                unsigned(wake), unsigned(lateFlip), fast, windows, end - warm, unsigned(steady),
                unsigned(peak), unsigned(tail), missed, s.holds, s.controller.intervalStats().qualityPercent());
    check(!fast && !windows && !missed, "burst spacing or sustained full refresh");
    check(steady <= 9500 && peak <= steady + 4000 && tail <= steady + 500, "burst latency");
}

// Keep one uninterrupted 120/120 session across nine changing source
// rates. The near-refresh policy must leave the full-refresh path alone.
struct Leg { Us peak = 0, end = 0; };
std::array<Leg, 9> sweep(bool smooth, bool impaired)
{
    constexpr unsigned rates[] = {119,116,100,90,70,90,100,116,119};
    std::array<Leg, 9> legs{};
    Stream s(session(smooth, 0, 120));
    assert(!s.controller.parameters().scheduledNearRefresh);
    Us slot = Origin, lastArrival = 0;
    unsigned i = 0;
    for (size_t leg = 0; leg < legs.size(); ++leg) {
        const auto start = slot;
        while (slot - start < 150 * Second) {
            const auto age = slot - start;
            const auto rate = rates[leg] + .8 * std::sin(double(age) / 1500000);
            const bool stress = age >= 20 * Second && age < 70 * Second;
            const Us delay = impaired && stress ?
                (i % 239 == 0 ? 26000 : i % 9 < 2 ? 6300 : (i * 1009) % 1800) : 0;
            lastArrival = std::max(lastArrival + 1, slot + delay);
            const auto submit = std::max(s.available, lastArrival + 40);
            const auto decoded = submit + 800 + i % 300;
            const auto now = std::max(decoded + 10, s.accepted);
            const auto ready = now + 340;
            PacedFrame f(nullptr, int(i), uint32_t(0xffff0000ULL + slot * 9 / 100), true, decoded);
            f.setDeliveryTimeline(lastArrival - 200, lastArrival, submit);
            f.setDecoderOutputComplete(true);
            s.decision = s.controller.schedule(f, now);
            s.controller.notePreparationDuration(ready - now, 0, ready);
            s.submit(i, ready, ready + 50, 100, false, 0);
            s.available = ready + 50;
            s.feedback(s.available, 0);
            auto& result = legs[leg];
            result.end = s.decision.playoutDelayUs;
            if (stress) result.peak = std::max(result.peak, result.end);
            slot += Us(std::llround(Second / rate));
            ++i;
        }
        check(s.controller.intervalStats().evaluatedUs > Second, "missing recovery observations");
    }
    return legs;
}

void slowSource(bool smooth, Us miss, unsigned releaseFrames)
{
    Stream s(session(smooth, 2));
    unsigned tested = 0, fast = 0;
    Us steady = 0;
    for (unsigned i = 0; i < 40 * 60; ++i) {
        const auto at = Us(i) * Second / 60;
        const auto previous = s.flip;
        const bool late = i >= 20 * 60 && i % 60 == 30;
        s.frame(i, at, 0, 0, 10, 1390, false, late ? miss : 0, 0, true);
        if (i < 20 * 60) continue;
        if (i % 60 == 29) steady = s.flip - (Origin + at);
        if (i % 60 == 31) {
            ++tested;
            fast += (s.flip - previous) * 235 <= 2 * Second;
        }
        if (i % 60 == 30 + releaseFrames)
            check(s.flip - (Origin + at) <= steady + 500, "60 FPS recovery retained delay");
    }
    std::printf("60 FPS judder=%d miss=%u fast=%u/%u\n", smooth, unsigned(miss), fast, tested);
    check(tested == 20 && !fast, "late 60 FPS flip compressed the following interval");
}

void eligibility()
{
    auto config = session(false, 1);
    auto enabled = [&](bool scheduled = true) {
        return bool(vrrTimingParametersForSession(config, true, scheduled).scheduledNearRefresh);
    };
    check(enabled() && !enabled(false), "native schedule required");
    config.fixedRefresh = true;
    check(!enabled(), "fixed refresh affected");
    config.fixedRefresh = false;
    config.vrr18IntervalFeedback = false;
    check(!enabled(), "historical policy affected");
    config.vrr18IntervalFeedback = true;
    for (int fps : {60, 100, 112, 113, 116, 119, 120, 121}) {
        config.streamRateHz = fps;
        check(enabled() == (fps >= 113 && fps < 120), "near refresh boundary");
    }
}

void handoff()
{
    using Guard = Vrr13::ScheduledHandoff;
    Guard repair;
    Us flip = 1000000;
    for (unsigned i = 1; i <= 5; ++i) {
        flip += 11000;
        repair.observe(i, flip - 1350, flip + 1300, flip, Period);
    }
    auto release = [&](Us submit, Us queue, Us received) {
        return repair.repairWait(flip + 17600, flip + 4000, Period, 8620, queue,
                                 submit, 17600, 11000, 17600, received);
    };
    const auto matched = release(flip - 1350, 0, flip - 2000);
    check(matched.releaseUs == flip + 14666 && matched.fineUs == 500,
          "isolated slow flip needs a bounded advance");
    check(release(flip - 1351, 0, flip - 2000).releaseUs == flip + 16000,
          "unmatched feedback advanced a repair");
    check(!release(flip - 1350, 17600, flip - 2000).releaseUs &&
          !release(flip - 1350, 0, flip - 21000).releaseUs,
          "repair held a full queue or an aged picture");

    Guard h;
    constexpr Us stream = 8621, now = 100000, target = now + 20000;
    auto plan = [&](Us queue, Us gap, Us shortest) {
        return h.plan(target, now, Period, stream, queue, 90000, gap, shortest);
    };
    for (unsigned i = 1; i <= 3; ++i) {
        check(!plan(0, stream, stream).releaseUs, "early hold without three matches");
        const Us at = now - (4 - i) * stream;
        h.observe(i, at, at + 4000, at + 1400, Period);
    }
    // M6 consumes normal feedback after Present. An outstanding latest
    // flip is routine, even with no report delay. Protect the upload lead.
    auto guarded = h;
    guarded.observe(4, now, now + 4000, now + 1400, Period);
    const auto last = now + stream;
    const auto at = last + 8200;
    for (Us shortest : {8200, 8300, 8621}) {
        const auto wait = guarded.plan(at + 1500, at, Period, stream, 0, last, stream, shortest);
        check(wait.releaseUs == at + 188, "qualified early flip spent more than one margin");
    }
    const auto limited = plan(500, stream, stream);
    check(limited.releaseUs == now + stream - 500 && limited.fineUs == 500, "handoff bound");
    check(!plan(stream, stream, stream).releaseUs, "decoder backlog held");
    check(plan(0, 16667, 16667).releaseUs == now + 16667, "slower source hold");
    check(!h.plan(400000, 390000, Period, stream, 0, 90000, stream, stream).releaseUs, "stale hold");
    check(!h.plan(now + Guard::HorizonUs + 1, now, Period, stream, 0, 90000, stream, stream).releaseUs,
          "distant target held");
    Us clock = limited.releaseUs - 25;
    unsigned pauses = 0;
    const auto submitted = limited.finish([&] { return clock; }, [&] { ++clock; ++pauses; });
    check(submitted == limited.releaseUs && pauses == 25, "setup added to the wait");
    clock = limited.releaseUs - 1;
    pauses = 0;
    limited.finish([&] { return clock; }, [&] { ++pauses; });
    check(pauses == 64, "stalled handoff clock");
}
}

int main()
{
    eligibility();
    handoff();
    noise(true, 0, 8000, Output::VariableUpload, 1);
    for (bool smooth : {false, true}) {
        const auto clean = sweep(smooth, false);
        const auto jitter = sweep(smooth, true);
        unsigned recovered = 0;
        for (size_t i = 0; i < jitter.size(); ++i) {
            recovered += jitter[i].peak > clean[i].peak + 500 && jitter[i].peak > jitter[i].end + 500;
        }
        std::printf("Reduce Judder %d: %u/9 legs added protection and released it\n", smooth, recovered);
        check(recovered == jitter.size(), "nine-leg recovery");
        slowSource(smooth, 8300, 3);
        slowSource(smooth, 10000, 10);
        for (int mode : {0, 1, 2}) {
            for (Us delay : {0, 8000}) {
                for (auto path : {Output::Scheduled, Output::Early, Output::VariableUpload})
                    noise(smooth, mode, delay, path);
                for (Us wake : {0, 280})
                    burst(smooth, mode, delay, wake, 0);
            }
            burst(smooth, mode, 0, 280, 420);
        }
    }
    return failures ? 1 : 0;
}
