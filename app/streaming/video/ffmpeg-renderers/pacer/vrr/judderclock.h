#pragma once
#include "vrrtypes.h"

// Port of Moonlight 7 core-repair 0.3.2. All absolute times here use the
// worker's LiGetMicroseconds clock. No native timestamps cross this boundary.
namespace Judder
{

// Fit a local source clock from real RTP samples. A stable game rate below
// the display ceiling leaves space to schedule the same number of presents.
// This has no sleeper or FIFO. The presenter owns the one final deadline.
enum { REPAIR_WINDOW = 32, REPAIR_RECENT = 16, REPAIR_WARMUP = 12 };
typedef struct {
    uint32_t count, sequence;
    int transfer;
    bool lost;
    struct {
        uint32_t rtp;
        uint64_t ready;
    } history[REPAIR_WINDOW];
} RepairClock;

typedef struct {
    uint64_t target;
    uint32_t period;
    float phase; // Zero retains the original picture.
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
    RepairFit fit = {period, period * (n + 1) / 2 - (double)sum / n};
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

inline RepairSlot plan(RepairClock* clock, const PacedFrame& frame, int transfer, uint64_t now,
                       uint64_t previous, uint32_t refresh, uint32_t threshold, uint32_t margin)
{
    RepairSlot out{};
    const uint64_t decoded = frame.decodeCompleteUs();
    const uint32_t sequence = uint32_t(frame.frameNumber());
    const bool loss = clock->lost || frame.lostPackets();
    clock->lost = frame.lostPackets() != 0;
    uint32_t rtp = frame.rtpTimestamp(), count = clock->count;
    uint32_t last = count ? clock->history[count - 1].rtp : rtp;
    uint32_t gap = rtp - last;
    if (!refresh || !frame.timestampValid() || !decoded || decoded > now || !frame.reassembledUs() ||
        frame.reassembledUs() > frame.decodeSubmitUs() || frame.decodeSubmitUs() > decoded) {
        clock->count = 0;
        return out;
    }
    if (clock->sequence + 1 != sequence || clock->transfer != transfer || !previous || !gap || gap > 4500)
        count = 0;
    clock->sequence = sequence;
    clock->transfer = transfer;

    if (count >= REPAIR_WARMUP) {
        RepairFit fit = repair_predict(clock);
        double slope = fit.period, prediction = fit.next;
        uint32_t short_span = last - clock->history[count - 6].rtp;
        // Drop lock promptly on sustained rate changes, gaps, desktop idle,
        // or a source close enough to refresh that waiting could block decode.
        if (slope < 720 || slope > 2250 || slope * 100 < refresh * 12.0 || short_span < slope * 4.4 ||
            short_span > slope * 5.6 || gap < slope * .42 || gap > slope * 1.65 || prediction < slope * .5 ||
            prediction > slope * 1.5) {
            count = 0;
        } else {
            uint32_t period = (uint32_t)(slope * 100 / 9 + .5);
            uint32_t slot = (uint32_t)(prediction + .5);
            uint32_t error = gap > slot ? gap - slot : slot - gap;
            // Predict the late end of the recent delivery distribution. Exclude
            // time spent waiting to start decode so our own hold cannot feed back.
            uint64_t ready[REPAIR_WINDOW];
            for (unsigned i = 0; i < count; ++i) {
                uint64_t projected = clock->history[i].ready + (count - i) * period;
                unsigned j = i;
                while (j && ready[j - 1] > projected) {
                    ready[j] = ready[j - 1];
                    --j;
                }
                ready[j] = projected;
            }
            // A decode completion still needs the base draw and a handoff.
            // Leave 0.5 ms for their variation before admitting the pixel pass.
            uint64_t reserve = ready[(count * 95 - 1) / 100] + margin + 500;
            // Leave a quarter frame for arrival variation. The worker holds
            // only until the accepted deadline, after native submission.
            uint64_t cap = ready[count / 2] + period * 3 / 4;
            if (reserve > cap)
                reserve = cap;
            uint64_t next = previous + period;
            // Normally move slowly to avoid adding jitter. When the game speeds
            // up, shed excess delay before the presenter has to release early.
            // Never use the faster adjustment to add latency.
            uint64_t slew = period / 128;
            if (next > cap)
                slew = next - cap > period / 8 ? period / 16 : period / 32;
            if (reserve < next - slew)
                reserve = next - slew;
            if (reserve > next + slew)
                reserve = next + slew;
            // Leave at least a real upload window even if delivery missed the
            // predicted slot. Never queue a stale clock or run a late GPU pass.
            uint64_t floor = now + margin * 3 / 4;
            uint64_t target = reserve > floor ? reserve : floor;
            if (target - now <= 25000 && target > previous && target - previous >= refresh) {
                out.target = target;
                out.period = period;
                const bool candidate = !loss && error * 100 >= threshold * 9;
                // Interpolate late frames and limit forward projection of early
                // frames to a quarter of the observed motion. Reject extreme ratios.
                if (candidate && slot * 2 >= gap && slot * 4 <= gap * 5 && reserve >= now + margin)
                    out.phase = float(slot) / gap;
            } else
                count = 0;
        }
    }
    if (count == REPAIR_WINDOW) {
        for (unsigned i = 1; i < count; ++i)
            clock->history[i - 1] = clock->history[i];
        --count;
    }
    clock->history[count].rtp = rtp;
    clock->history[count].ready = frame.reassembledUs() + (decoded - frame.decodeSubmitUs());
    clock->count = count + 1;
    out.retain = clock->count >= REPAIR_WARMUP;
    return out;
}
} // namespace Judder
