#include "CaptureClock.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

static void deliver(CAPTURE_CLOCK_TRACKER* tracker, uint64_t tx, uint64_t outbound,
                    uint64_t inbound, int64_t offset)
{
    const uint64_t rx = (uint64_t)((int64_t)(tx + outbound) - offset);
    assert(captureClockBeginProbe(tracker, tx));
    assert(captureClockAccept(tracker, tx, rx, rx + 10, tx + outbound + 10 + inbound));
}

static void checkBound(const CAPTURE_CLOCK_TRACKER* tracker, uint64_t now,
                       uint64_t capture, int64_t offset, uint64_t minimum)
{
    LI_CAPTURE_CLOCK_ESTIMATE estimate;
    assert(captureClockSelect(tracker, now, capture, &estimate));
    assert(llabs(estimate.offsetUs - offset) <= (int64_t)estimate.uncertaintyUs);
    assert(estimate.uncertaintyUs >= minimum);
}

static void checkCadenceAndFreshness(void)
{
    CAPTURE_CLOCK_TRACKER tracker = {0};
    LI_CAPTURE_CLOCK_ESTIMATE estimate;
    const uint64_t first = 1000000;
    assert(captureClockBeginProbe(&tracker, first));
    assert(!captureClockBeginProbe(&tracker, first + CAPTURE_CLOCK_COLD_PERIOD_US));
    const uint64_t retry = first + CAPTURE_CLOCK_REPLY_TIMEOUT_US;
    assert(captureClockBeginProbe(&tracker, retry));
    assert(!captureClockAccept(&tracker, first, first, first, retry + 5));
    assert(!captureClockAccept(&tracker, retry, retry + 30, retry + 20, retry + 50));
    assert(captureClockAccept(&tracker, retry, retry + 50, retry + 60, retry + 110));
    assert(!captureClockAccept(&tracker, retry, retry + 50, retry + 60, retry + 110));
    assert(!captureClockSelect(&tracker, retry + 109, 0, &estimate));
    assert(captureClockSelect(&tracker, retry + 110, 0, &estimate));
    assert(!captureClockSelect(&tracker, retry + 110 + CAPTURE_CLOCK_WINDOW_US, 0, &estimate));
    captureClockReset(&tracker);
    assert(!captureClockBeginProbe(&tracker, retry));
    assert(!captureClockAccept(&tracker, retry, retry, retry, retry + 50));

    uint64_t tx = retry + CAPTURE_CLOCK_REPLY_TIMEOUT_US;
    for (unsigned int i = 0; i < CAPTURE_CLOCK_COLD_PROBES; ++i) {
        deliver(&tracker, tx, 300, 400, -10000);
        assert(!captureClockBeginProbe(&tracker, tx + CAPTURE_CLOCK_COLD_PERIOD_US - 1));
        if (i + 1 < CAPTURE_CLOCK_COLD_PROBES) {
            tx += CAPTURE_CLOCK_COLD_PERIOD_US;
        }
    }
    assert(!captureClockBeginProbe(&tracker, tx + CAPTURE_CLOCK_STEADY_PERIOD_US - 1));
    tx += CAPTURE_CLOCK_STEADY_PERIOD_US;
    deliver(&tracker, tx, 300, 400, -10000);
    const uint64_t generation = tracker.generation;

    // A probe received in the future is excluded even if its transport was fast.
    assert(captureClockSelect(&tracker, tx + 600, 0, &estimate));
    assert(estimate.uncertaintyUs > 500);
    assert(!captureClockSelect(&tracker, tx + 710, UINT64_MAX, &estimate));
    assert(!captureClockSelect(&tracker, tx + 710 + CAPTURE_CLOCK_WINDOW_US, 0, &estimate));
    tx += CAPTURE_CLOCK_WINDOW_US + CAPTURE_CLOCK_REPLY_TIMEOUT_US;
    deliver(&tracker, tx, 300, 400, -10000);
    assert(tracker.generation != generation);
    assert(captureClockSelect(&tracker, tx + 710, 0, &estimate));

    // A backwards client clock discards history and cannot reuse a probe echo.
    assert(!captureClockBeginProbe(&tracker, tx - 1));
    assert(!captureClockSelect(&tracker, tx, 0, &estimate));
    assert(!captureClockBeginProbe(&tracker, tx));
    assert(captureClockBeginProbe(&tracker, tx + 1));
    assert(!captureClockAccept(&tracker, tx, tx + 1, tx + 1, tx + 2));
}

static void checkAsymmetryAndSteps(void)
{
    const uint64_t first = 100000000;
    CAPTURE_CLOCK_TRACKER tracker = {0};
    deliver(&tracker, first, 5200, 800, -10000);
    checkBound(&tracker, first + 7000, first + 16000, -10000, 3000);
    deliver(&tracker, first + 200000, 800, 5200, -10000);
    // Opposing asymmetry changes the center, but cannot narrow a full probe bound.
    checkBound(&tracker, first + 207000, first + 216000, -10000, 3000);
    deliver(&tracker, first + 400000, 90000, 30000, -10000);
    LI_CAPTURE_CLOCK_ESTIMATE estimate;
    assert(captureClockSelect(&tracker, first + 521000, first + 525000, &estimate));
    assert(estimate.uncertaintyUs > 3000 && estimate.uncertaintyUs < 3300);

    tracker = (CAPTURE_CLOCK_TRACKER){0};
    deliver(&tracker, first, 300, 400, 0);
    const uint64_t generation = tracker.generation;
    deliver(&tracker, first + 200000, 300, 400, -16000000);
    assert(tracker.generation != generation);
    assert(!captureClockSelect(&tracker, first + 202000, 0, &estimate));
    assert(!captureClockSelect(&tracker, first + 202000, first + 16199000, &estimate));
    deliver(&tracker, first + 400000, 300, 400, -16000000);
    checkBound(&tracker, first + 402000, 0, -16000000, 350);
    checkBound(&tracker, first + 402000, first + 16399000, -16000000, 350);
    assert(!captureClockSelect(&tracker, first + 402000, first + 399000, &estimate));

    tracker = (CAPTURE_CLOCK_TRACKER){0};
    deliver(&tracker, first, 100, 5000, 0);
    deliver(&tracker, first + 200000, 2000, 200, 6000);
    checkBound(&tracker, first + 205000, 0, 6000, 1100);
    checkBound(&tracker, first + 205000, first + 196000, 6000, 1100);
}

static int64_t trueClientTime(uint64_t hostUs, int64_t ppm)
{
    return (int64_t)hostUs + 63010 + ((int64_t)hostUs - 1000000) * ppm / 1000000;
}

static void checkDrift(int64_t ppm)
{
    CAPTURE_CLOCK_TRACKER tracker = {0};
    for (uint64_t i = 0; i < 12; ++i) {
        const uint64_t hostRx = 1000000 + i * 530000;
        const uint64_t hostTx = hostRx + 15000;
        const uint64_t clientTx = (uint64_t)(trueClientTime(hostRx, ppm) - 100 - i * 8);
        const uint64_t clientRx = (uint64_t)(trueClientTime(hostTx, ppm) + 850 - i * 34);
        assert(captureClockBeginProbe(&tracker, clientTx));
        assert(captureClockAccept(&tracker, clientTx, hostRx, hostTx, clientRx));

        // Query the later capture before an earlier frame emitted by a reorder.
        for (uint64_t lag = 10000; lag <= 20000; lag += 10000) {
            const uint64_t capture = hostRx - lag;
            checkBound(&tracker, clientRx + 2000, capture, trueClientTime(capture, ppm) - (int64_t)capture, 0);
        }
    }
}

int main(void)
{
    checkCadenceAndFreshness();
    checkAsymmetryAndSteps();
    checkDrift(500);
    checkDrift(-500);
    puts("Capture clock: cadence, stale/future/out-of-order replies, reset, asymmetric bounds and both clock steps passed.");
    return 0;
}
