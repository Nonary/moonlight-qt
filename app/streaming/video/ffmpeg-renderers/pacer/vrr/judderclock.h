#pragma once
#include "vrrtypes.h"
#include "scheduledhandoff.h"

// Moonlight 7 core-repair 0.3.6. All times use LiGetMicroseconds.
// Preserve the original RTP clock even on reconstructed pictures.
namespace Judder {
// Fit a local source clock from real RTP samples. A stable game rate below
// the display ceiling leaves space to schedule the same number of presents.
// This has no sleeper or FIFO. The presenter owns the one final deadline.
enum { REPAIR_WINDOW = 32, REPAIR_RECENT = 16, REPAIR_WARMUP = 12, REPAIR_RECOVERY = 6 };
typedef struct {
    uint32_t count, sequence, recovering;
    int transfer;
    uint64_t target;
    uint64_t source;
    unsigned remaining;
    bool corrected;
    uint32_t phase, lost;
    struct {
        uint32_t rtp, motion;
        uint64_t ready;
    } history[REPAIR_WINDOW];
} RepairClock;

typedef struct {
    uint64_t target;
    uint32_t period, motion;
    float phase;
    bool retain;
} RepairSlot;

typedef struct {
    double period, next; // RTP ticks per frame and predicted offset from the last real frame
} RepairFit;

// Fit only prior real pictures. Current-frame error must not influence its
// own prediction. Differences from the newest timestamp handle RTP wrap.
static inline RepairFit repair_fit(const RepairClock* clock, unsigned n)
{
    const unsigned end = clock->count - 1;
    const uint32_t last = clock->history[end].rtp;
    int64_t sum = 0, weighted = 0;
    for (unsigned age = 0; age < n; ++age) {
        uint32_t ticks = last - clock->history[end - age].rtp;
        sum += ticks;
        weighted += (int64_t)ticks * (2 * (int)age + 1 - (int)n);
    }
    double period = 6.0 * weighted / (n * (n * n - 1));
    RepairFit fit = { period, period * (n + 1) / 2 - (double)sum / n };
    return fit;
}

static inline RepairFit repair_predict(const RepairClock* clock)
{
    RepairFit fit = repair_fit(clock, clock->count);
    // Wait for at least eight older samples to distinguish the two trends.
    if (clock->count >= REPAIR_RECENT + 8 && fit.period > 0) {
        RepairFit recent = repair_fit(clock, REPAIR_RECENT);
        double shift = recent.next - fit.next;
        // Measure disagreement in sixteenths of a frame. Ignore the first
        // sixteenth, then blend over two more for phase and five for rate.
        // Rate needs more damping since it shifts every projected arrival.
        double drift = 16 * (shift < 0 ? -shift : shift) / fit.period - 1;
        if (drift > 0) {
            fit.next += shift * (drift < 2 ? drift / 2 : 1);
            fit.period += (recent.period - fit.period) * (drift < 5 ? drift / 5 : 1);
        }
    }
    return fit;
}

// Only shorten warmup after an established cadence. Require five
// consistent intervals before using a shorter fit after a hitch.
static inline unsigned repair_warmup(const RepairClock* clock)
{
    return clock->recovering ? REPAIR_RECOVERY : REPAIR_WARMUP;
}

static inline int repair_settled(const RepairClock* clock, unsigned n, double period)
{
    for (unsigned i = clock->count - n + 1; i < clock->count; ++i) {
        uint32_t gap = clock->history[i].rtp - clock->history[i - 1].rtp;
        if (gap < period * .85 || gap > period * 1.15)
            return 0;
    }
    return 1;
}

// Motion is measured between successive intended RTP phases. Keep this
// independent of network arrival, CPU readiness and deadline adjustments.
static inline uint32_t repair_motion_slot(
    const RepairClock* clock, RepairFit fit, int32_t offset, uint32_t gap, uint32_t refresh)
{
    // The last original is the motion anchor when entering from ordinary VRR.
    // Steer a fifth of the way toward the fit on each frame, including entry.
    int32_t predicted = (int32_t)((4 * (offset + fit.period) + fit.next) / 5 + .5);
    // Correct a single outlier on a steady source. During sustained variation
    // limit retiming to a tenth of a frame so we follow a real change of pace.
    for (unsigned i = clock->count - 5; i < clock->count; ++i) {
        uint32_t delta = clock->history[i].rtp - clock->history[i - 1].rtp;
        if (delta < fit.period * .9375 || delta > fit.period * 1.0625) {
            int32_t limit = (int32_t)(fit.period / 10);
            if (predicted > (int32_t)gap + limit)
                predicted = (int32_t)gap + limit;
            if (predicted < (int32_t)gap - limit)
                predicted = (int32_t)gap - limit;
            break;
        }
    }
    // Keep adjacent motion samples strictly ordered, including at RTP wrap.
    int32_t ticks = predicted - offset;
    int32_t minimum = (int32_t)(((refresh + 1) * 9 + 99) / 100);
    // A long interval in an otherwise faster sequence can miss a flip
    // around the second refresh. Bring that picture forward in time with
    // interpolation. Don't force steady slower games onto a faster clock.
    int32_t slow = (int32_t)((2 * refresh - Vrr13::ScheduledHandoff::leadUs(refresh)) * 9 / 100);
    if (fit.period < slow && ticks > slow) {
        int32_t earliest = (int32_t)((3 * gap + 3) / 4) - offset;
        int32_t limited = earliest > slow ? earliest : slow;
        if (ticks > limited)
            ticks = limited;
    }
    if (ticks < minimum)
        ticks = minimum;
    if (ticks > 2250)
        ticks = 2250;
    return ticks + offset > 0 ? (uint32_t)(ticks + offset) : gap;
}

// Project prior delivery costs to the new source phase. Spacing samples
// by ordinal instead makes changes in game rate look like network jitter.
static inline uint64_t repair_reserve(const RepairClock* clock, uint32_t phase, uint32_t nominal,
    uint32_t margin, uint64_t next, uint32_t threshold)
{
    uint64_t ready[REPAIR_WINDOW];
    for (unsigned i = 0; i < clock->count; ++i) {
        int32_t ticks = (int32_t)(phase - clock->history[i].motion);
        uint64_t projected = clock->history[i].ready + (int64_t)ticks * 100 / 9;
        unsigned j = i;
        while (j && ready[j - 1] > projected) {
            ready[j] = ready[j - 1];
            --j;
        }
        ready[j] = projected;
    }
    // Cover the observed spread of packet completion and decode work.
    // Keep the low-jitter allowance at 2 ms and leave room for upload
    // during bursts, bounded by this interval and the absolute age cap.
    uint64_t early = ready[clock->count / 5], late = ready[(clock->count * 95 - 1) / 100];
    uint64_t extra = late - early;
    if (extra < 2000)
        extra = 2000;
    if (extra > 4000)
        extra = 4000;
    uint64_t reserve = late + margin + extra;
    uint64_t cap = early + nominal * 9 / 8;
    if (reserve > cap)
        reserve = cap;
    // Ignore small fluctuations. Never deliberately slew past tolerance.
    uint64_t delta = reserve > next ? reserve - next : next - reserve;
    uint64_t step = delta > 750 ? (delta - 750) / 8 : 0;
    // Build gently while the history is short. With a full window the
    // measured spread can justify using the whole tolerance in either direction.
    uint32_t limit = clock->count < REPAIR_WINDOW && reserve > next ? threshold / 2 : threshold;
    if (step > limit)
        step = limit;
    return reserve > next ? next + step : next - step;
}

// Fit one of two pictures into the available time. The intended interval
// always comes from motion, before any adjustment for delivery or upload.
static inline uint64_t repair_deadline(const RepairClock* clock, uint32_t phase, uint32_t nominal,
    uint32_t period, uint64_t previous, uint64_t now, uint64_t latest, uint32_t refresh, uint32_t threshold,
    uint32_t margin, int reconstruct, int starting)
{
    uint64_t intended = previous + period;
    uint32_t upload = margin > 2000 ? 1850 : 1500;
    uint64_t floor = now + (reconstruct ? margin : upload);
    if (floor < previous + refresh)
        floor = previous + refresh;
    // Cold start only. If the first original is already late, leave enough
    // lead to avoid alternating between a late original and an early repair.
    // This initial miss is still charged against its full motion interval.
    if (starting && !reconstruct && floor > intended + threshold && floor < now + margin)
        floor = now + margin;
    if (latest < floor)
        return 0;
    uint64_t target = repair_reserve(clock, phase, nominal, margin, intended, threshold);
    if (target < floor)
        target = floor;
    if (target > latest)
        target = latest;
    if (!(starting && !reconstruct) && (target > intended + threshold || target + threshold < intended))
        return 0;
    return target;
}

inline RepairSlot predict(RepairClock* clock, const PacedFrame& frame, int transfer, uint64_t now,
    uint64_t previous, uint32_t refresh, uint32_t threshold, uint32_t margin, bool allowShader = true,
    bool displayCadence = false)
{
    RepairSlot out { };
    const auto decoded = frame.decodeCompleteUs();
    const uint32_t sequence = uint32_t(frame.frameNumber());
    uint32_t rtp = frame.rtpTimestamp(), count = clock->count;
    uint32_t last = count ? clock->history[count - 1].rtp : rtp;
    uint32_t gap = rtp - last;
    if (!refresh || !frame.timestampValid() || !decoded || decoded > now || !frame.reassembledUs()
        || frame.reassembledUs() > frame.decodeSubmitUs() || frame.decodeSubmitUs() > decoded) {
        clock->count = clock->recovering = 0;
        return out;
    }
    if (clock->sequence + 1 != sequence || clock->transfer != transfer || !previous || !gap || gap > 9000) {
        clock->recovering = count = 0;
    } else if (gap > 4500) {
        clock->recovering = clock->recovering || count >= REPAIR_WARMUP;
        count = 0;
    }
    clock->sequence = sequence;
    clock->transfer = transfer;

    if (count >= repair_warmup(clock)) {
        RepairFit fit = repair_predict(clock);
        // A catch-up burst may precede five good intervals. Use that clean
        // tail for a fast restart. Otherwise keep samples for normal warmup
        // so a variable game cannot get stuck waiting for five perfect gaps.
        if (count < REPAIR_WARMUP && !repair_settled(clock, count, fit.period)) {
            RepairFit tail = repair_fit(clock, REPAIR_RECOVERY);
            if (!repair_settled(clock, REPAIR_RECOVERY, tail.period))
                goto remember;
            for (unsigned i = 0; i < REPAIR_RECOVERY; ++i)
                clock->history[i] = clock->history[count - REPAIR_RECOVERY + i];
            clock->count = count = REPAIR_RECOVERY;
            fit = tail;
        }
        double slope = fit.period, prediction = fit.next;
        uint32_t short_span = last - clock->history[count - 6].rtp;
        // Keep 10% of a refresh interval free for catch-up (109 FPS at 120 Hz).
        // A compositor-owned FIFO needs no catch-up slot. Allow a matched
        // source within 1% of refresh without changing its actual deadlines.
        double rate_floor = refresh * (displayCadence ? .99 : 1.1) * 9 / 100;
        if (rate_floor < 720)
            rate_floor = 720;
        // RTP resolution is one tick. At a rate boundary, periodic jitter
        // can bias each short fit in the same direction after every reset.
        if (slope < rate_floor && slope >= rate_floor - .5)
            fit.period = slope = rate_floor;
        if (slope > 2250 && slope <= 2250.5)
            fit.period = slope = 2250;
        int eligible_rate = slope >= rate_floor && slope <= 2250;
        // Drop lock promptly on sustained rate changes, gaps, desktop idle,
        // or a source close enough to refresh that waiting could block decode.
        if (!eligible_rate && count < REPAIR_WINDOW && rate_floor <= 2250 && slope >= rate_floor - 4
            && slope <= 2254) {
            // Keep collecting originals until the full fit can settle the rate.
            clock->recovering = 0;
        } else if (!eligible_rate || short_span < slope * 4.2 || short_span > slope * 5.8 || gap < slope * .42
            || gap > slope * 1.75 || prediction < slope * .5 || prediction > slope * 1.5) {
            clock->recovering = eligible_rate;
            count = 0;
        } else {
            int starting = count == REPAIR_WARMUP && !clock->recovering && !clock->target;
            if (count >= REPAIR_WARMUP)
                clock->recovering = 0;
            const uint32_t nominal = (uint32_t)(slope * 100 / 9 + .5);
            const int32_t offset = clock->target == previous ? (int32_t)(clock->phase - last) : 0;
            uint32_t slot = repair_motion_slot(clock, fit, offset, gap,
                                               displayCadence ? refresh * 9 / 10 : refresh);
            uint32_t error = gap > slot ? gap - slot : slot - gap;
            int needs_repair = error * 100 >= threshold * 9;
            bool candidate = allowShader && needs_repair && !frame.lostPackets() && !clock->lost;
            int reconstruct = candidate && slot * 2 >= gap && slot * 4 <= gap * 5;
            if (displayCadence) {
                // Motion only. Anchor every correction to the last real
                // picture and keep the worker's existing submission time.
                if (reconstruct && now - frame.reassembledUs() < Vrr13::ScheduledHandoff::RepairAgeUs)
                    out.phase = float(slot) / gap;
                goto remember;
            }
            if (needs_repair && !reconstruct)
                slot = gap;

            // The CPU releases before the display target. Share the presenter's
            // queue budget and cap the whole slot from the first packet.
            uint64_t received = frame.receiveUs() && frame.receiveUs() <= frame.reassembledUs()
                ? frame.receiveUs()
                : frame.reassembledUs();
            uint64_t lead = Vrr13::ScheduledHandoff::leadUs(refresh);
            uint64_t queued = frame.decodeSubmitUs() - frame.reassembledUs();
            for (;;) {
                // A shader miss must not leave an unmodified picture on the
                // corrected motion clock. Try the real RTP phase once instead.
                int32_t ticks = (int32_t)slot - offset;
                if (ticks > 0 && ticks <= 2250) {
                    uint32_t period = (uint32_t)(ticks * 100 + 4) / 9;
                    uint64_t latest
                        = now - Vrr13::ScheduledHandoff::queueChargeUs(queued, period) + period + lead;
                    if (latest > received + Vrr13::ScheduledHandoff::RepairAgeUs)
                        latest = received + Vrr13::ScheduledHandoff::RepairAgeUs;
                    uint64_t target = period > refresh && queued < period
                        ? repair_deadline(clock, last + slot, nominal, period, previous, now, latest, refresh,
                              threshold, margin, reconstruct, starting)
                        : 0;
                    if (target) {
                        out.target = target;
                        out.motion = last + slot;
                        out.period = period;
                        if (reconstruct)
                            out.phase = float(slot) / gap;
                        break;
                    }
                }
                if (slot == gap)
                    break;
                slot = gap;
                reconstruct = 0;
            }
            // A missed delivery budget does not invalidate the RTP rate fit.
        }
    }
remember:
    clock->lost = frame.lostPackets();
    clock->target = out.target;
    clock->phase = out.motion;
    if (count == REPAIR_WINDOW) {
        for (unsigned i = 1; i < count; ++i)
            clock->history[i - 1] = clock->history[i];
        --count;
    }
    clock->history[count].rtp = rtp;
    clock->history[count].motion = out.target ? out.motion : rtp;
    clock->history[count].ready = frame.reassembledUs() + (now - frame.decodeSubmitUs());
    clock->count = count + 1;
    out.retain = clock->count >= repair_warmup(clock);
    return out;
}

// Original pictures after a repair keep the last successful handoff.
// Move toward ordinary VRR over at most one source-fit window. The native
// interval remains the score reference throughout this transition.
inline RepairSlot plan(RepairClock* clock, const PacedFrame& frame, int transfer, uint64_t now,
    uint64_t previous, uint32_t refresh, uint32_t threshold, uint32_t margin,
    uint64_t source, uint64_t nativeTarget, bool allowShader = true)
{
    using Handoff = Vrr13::ScheduledHandoff;
    const auto interval = source - clock->source;
    const auto lead = Handoff::leadUs(refresh);
    const auto priorMotion = clock->phase;
    const auto gap = clock->count ? frame.rtpTimestamp() - clock->history[clock->count - 1].rtp : 0;
    const bool continuous = previous && clock->transfer == transfer && gap && gap <= 4500 &&
        clock->sequence + 1 == uint32_t(frame.frameNumber()) && frame.timestampValid() &&
        frame.decodeCompleteUs() && frame.decodeCompleteUs() <= now;
    auto slot = predict(clock, frame, transfer, now, previous, refresh, threshold, margin, allowShader);
    if (slot.target) {
        clock->remaining = REPAIR_WINDOW;
    } else if (clock->remaining && continuous && refresh && interval >= refresh - lead &&
               interval <= Handoff::RepairAgeUs && frame.reassembledUs() &&
               frame.reassembledUs() <= frame.decodeSubmitUs() && frame.decodeSubmitUs() <= frame.decodeCompleteUs()) {
        const uint64_t intended = previous + interval;
        uint64_t desired = intended;
        if (clock->corrected) {
            const auto ticks = frame.rtpTimestamp() - priorMotion;
            const uint64_t motion = (uint64_t(ticks) * 100 + 4) / 9;
            if (motion >= refresh - lead && motion <= Handoff::RepairAgeUs)
                desired = std::clamp(previous + motion, intended - threshold, intended + threshold);
        } else if (clock->remaining < REPAIR_WINDOW) {
            desired = std::clamp(nativeTarget, intended - threshold / 2, intended + threshold / 2);
        }
        desired = std::max(desired, std::min(intended + threshold, now + lead + lead / 2));
        const auto queued = frame.decodeSubmitUs() - frame.reassembledUs();
        const auto received = frame.receiveUs() && frame.receiveUs() <= frame.reassembledUs() ?
            frame.receiveUs() : frame.reassembledUs();
        const auto latest = std::min(received + Handoff::RepairAgeUs,
            now - Handoff::queueChargeUs(queued, interval) + interval + lead);
        const auto earliest = std::max(previous + refresh, now + lead);
        if (queued < interval && earliest <= latest && desired != nativeTarget)
            slot.target = std::clamp(desired, earliest, latest);
        --clock->remaining;
    } else clock->remaining = 0;
    clock->corrected = slot.phase > 0;
    clock->source = source;
    return slot;
}
} // namespace Judder
