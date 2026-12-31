#include "../../app/streaming/video/ffmpeg-renderers/dxgipresent.h"
#include "../../app/streaming/video/ffmpeg-renderers/d3d11decodecompletion.h"
#include "../../app/streaming/video/ffmpeg-renderers/d3d11fencewait.h"
#include "../../app/streaming/video/ffmpeg-renderers/d3d11presentpolicy.h"

#include <cstdio>
#include <limits>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../../app/streaming/video/ffmpeg-renderers/d3d11displayconfig.h"
#endif
#include "../../app/streaming/video/ffmpeg-renderers/dxgiwaitable.h"

namespace {
struct FakeSwapChain
{
    unsigned int interval = 99;
    unsigned int flags = 99;
    unsigned int calls = 0;
    long result = 0;

    long Present(unsigned int newInterval, unsigned int newFlags)
    {
        interval = newInterval;
        flags = newFlags;
        ++calls;
        return result;
    }
};
}

int main()
{
    constexpr unsigned int allowTearing = 0x200;
    FakeSwapChain swapChain;
    int failures = 0;
    const auto check = [&](bool condition, const char* message) {
        if (!condition) {
            std::fprintf(stderr, "FAIL: %s\n", message);
            ++failures;
        }
    };
#ifdef _WIN32
    {
        DISPLAYCONFIG_PATH_INFO path{};
        path.flags = DISPLAYCONFIG_PATH_ACTIVE | DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE;
        path.targetInfo.adapterId = {12, 3};
        path.targetInfo.id = 7;
        path.targetInfo.targetAvailable = TRUE;
        path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;

        DISPLAYCONFIG_MODE_INFO physical{};
        physical.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
        physical.adapterId = path.targetInfo.adapterId;
        physical.id = path.targetInfo.id;
        auto& signal = physical.targetMode.targetVideoSignalInfo;
        signal.pixelRate = 1633500000;
        signal.hSyncFreq = {371250, 1};
        signal.vSyncFreq = {165, 1};
        signal.activeSize = {3840, 2160};
        signal.totalSize = {4400, 2250};

        auto wrongType = physical;
        wrongType.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        std::vector<DISPLAYCONFIG_MODE_INFO> modes{physical, wrongType};
        const auto selected = [&] { return D3D11DisplayConfig::findTargetMode(path, modes); };
        const auto recovered = selected();
        check(recovered.mode == &modes[0] && !recovered.indexed,
              "index 65535 can recover physical timing without qualifying it for adaptive flips");
        modes[1] = physical;
        modes[1].adapterId.HighPart++;
        check(selected().mode == &modes[0], "target identity includes both halves of the adapter LUID");
        modes[1] = physical;
        check(!selected().mode, "duplicate matching target modes cannot be recovered");
        modes[1].id++;
        check(selected().mode == &modes[0], "different target IDs cannot make a match ambiguous");
        path.flags &= ~DISPLAYCONFIG_PATH_ACTIVE;
        check(!selected().mode, "inactive paths cannot use recovered timing");
        path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
        path.targetInfo.targetAvailable = FALSE;
        check(!selected().mode, "unavailable targets cannot use recovered timing");
        path.targetInfo.targetAvailable = TRUE;
        auto& candidateSignal = modes[0].targetMode.targetVideoSignalInfo;
        candidateSignal.pixelRate = 297000000;
        candidateSignal.hSyncFreq = {135000, 1};
        candidateSignal.vSyncFreq = {120, 1};
        candidateSignal.activeSize = {1920, 1080};
        candidateSignal.totalSize = {2199, 1125};
        check(!selected().mode, "the pixel and horizontal clocks require 2200 pixels per line");
        candidateSignal.totalSize.cx = 2200;
        check(selected().mode == &modes[0] && !selected().indexed,
              "consistent 120 Hz timing can be recovered");
        candidateSignal.pixelRate = 297020000;
        check(selected().mode == &modes[0], "small clock differences within 100 ppm are allowed");

        candidateSignal.pixelRate = 297000000;
        candidateSignal.hSyncFreq = {135013, 1};
        candidateSignal.vSyncFreq = {6001, 50};
        check(!selected().mode, "clock errors can compound beyond 100 ppm from pixel clock to VSync");
        candidateSignal.hSyncFreq = {135000, 1};
        candidateSignal.vSyncFreq = {121, 1};
        check(!selected().mode, "vertical frequency must agree with horizontal frequency and total height");

        candidateSignal.pixelRate = 148351648;
        candidateSignal.hSyncFreq = {67500000, 1001};
        candidateSignal.vSyncFreq = {60000, 1001};
        check(selected().mode == &modes[0] && !selected().indexed,
              "fractional refresh and its rounded pixel clock can be recovered");

        candidateSignal.pixelRate = 296703296;
        candidateSignal.hSyncFreq = {135000000, 1001};
        candidateSignal.vSyncFreq = {119988, 1001};
        check(!selected().mode, "a recovered signal at the 100 ppm replay boundary must be omitted");
        path.targetInfo.targetModeInfoIdx = 0;
        check(selected().mode == &modes[0] && selected().indexed,
              "the same signal remains valid when the path explicitly indexes it");
        path.targetInfo.targetModeInfoIdx = DISPLAYCONFIG_PATH_TARGET_MODE_IDX_INVALID;
        candidateSignal.vSyncFreq.Numerator = 119989;
        check(selected().mode == &modes[0] && !selected().indexed,
              "a recovered signal just inside the replay tolerance is accepted");

        candidateSignal = signal;
        modes[0].targetMode.targetVideoSignalInfo.vSyncFreq.Denominator = 0;
        check(!selected().mode, "missing signal timing cannot be recovered");

        path.targetInfo.targetModeInfoIdx = 0;
        check(selected().mode == &modes[0] && selected().indexed,
              "an explicitly indexed matching mode retains its existing handling");
        path.targetInfo.targetModeInfoIdx = 1;
        check(!selected().mode, "an explicit index pointing to a different target fails closed");
        path.targetInfo.targetModeInfoIdx = 2;
        check(!selected().mode, "an out-of-range explicit index fails closed");

        modes[0] = physical;
        path.flags = DISPLAYCONFIG_PATH_ACTIVE;
        path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        check(selected().mode == &modes[0] && !selected().indexed,
              "legacy missing index uses the full-width sentinel");
        --candidateSignal.totalSize.cx;
        check(!selected().mode, "legacy missing indices also reject inconsistent timing");
        path.targetInfo.modeInfoIdx = 0;
        check(selected().mode == &modes[0] && selected().indexed,
              "a legacy index still resolves its physical timing");
    }
#endif
    {
        using namespace DxgiWaitable;
        for (int bits = 0; bits < 8; ++bits)
            check(eligible(bits & 1, bits & 2, bits & 4) == (bits == 3),
                  "waitable DXGI fallback requires VRR, V-sync and real playback");
        for (int bits = 0; bits < 8; ++bits) {
            const bool native = bits & 1, lowLatency = bits & 2, preferTearing = bits & 4;
            const bool expected = native && lowLatency && !preferTearing;
            check(compositionRequested(native, lowLatency, preferTearing, nullptr) == expected &&
                  compositionRequested(native, lowLatency, preferTearing, "1") == expected,
                  "Composition requires qualified low-latency playback and yields to supported tearing");
            check(!compositionRequested(native, lowLatency, preferTearing, "0"), "DXGI override wins");
        }
        check(useAdmission(true, false), "DXGI fallback uses its configured waitable chain");
        check(!useAdmission(true, true), "composition must never acquire an idle DXGI chain permit");
        check(!useAdmission(false, false), "ordinary DXGI must not wait on an unavailable permit");
        Admission admission;
        uint64_t now = 0;
        unsigned calls = 0;
        auto clock = [&] { return now; };
        auto signal = [&](unsigned ms) { ++calls; now += ms * 1000; return Wake::Signalled; };
        auto timeout = [&](unsigned ms) { ++calls; now += ms * 1000; return Wake::Timeout; };
        check(admission.acquire(admission.epoch(), clock, signal) == Status::Admitted && calls == 1,
              "even the first frame must wait for admission");
        admission.interrupt(false);
        check(admission.acquire(admission.epoch(), clock, signal) == Status::Admitted && calls == 1,
              "cancellation/resize before Present retains the consumed permit");
        admission.presented(true);
        check(admission.acquire(admission.epoch(), clock, timeout) == Status::Timeout && now == 51000,
              "queue saturation is bounded and must not admit rendering");
        auto oldEpoch = admission.epoch();
        check(admission.acquire(oldEpoch, clock, [&](unsigned) {
                  admission.interrupt(false); return Wake::Signalled;
              }) == Status::Interrupted, "a signal racing resize must not admit stale rendering");
        check(admission.acquire(admission.epoch(), clock, signal) == Status::Admitted && calls == 51,
              "a signal consumed during interruption is retained for the next frame");
        admission.presented(true);
        check(admission.acquire(admission.epoch(), clock, [](unsigned) { return Wake::Failed; }) == Status::Failed,
              "native wait failure must not admit rendering");
        admission.interrupt(true);
        check(admission.acquire(admission.epoch(), clock, signal) == Status::Interrupted && calls == 51,
              "shutdown remains cancelled even when the waiter starts after interruption");
        Admission stalled;
        unsigned stalledCalls = 0;
        check(stalled.acquire(0, [] { return uint64_t{1}; }, [&](unsigned) {
                  ++stalledCalls; return Wake::Timeout;
              }) == Status::Timeout && stalledCalls == 50, "a stalled clock still has a finite wait bound");
        Admission interrupted;
        unsigned slices = 0;
        check(interrupted.acquire(0, clock, [&](unsigned ms) {
                  if (++slices == 50) interrupted.interrupt(false);
                  return timeout(ms);
              }) == Status::Interrupted, "a window change on the final slice supersedes timeout recovery");

        Admission playback;
        unsigned resets = 0;
        bool canQueue = true;
        auto queueReset = [&](Status cause) {
            check(cause == Status::Timeout, "only exhausted waits should request timeout recovery");
            ++resets;
            return canQueue;
        };
        auto foreground = [] { return true; };
        auto workPending = [](unsigned) { return false; };
        auto miss = [&] {
            const auto epoch = playback.epoch();
            check(playback.acquire(epoch, clock, timeout) == Status::Timeout,
                  "a timeout must never bypass queue admission");
            return epoch;
        };
        auto present = [&](bool accepted) {
            check(playback.acquire(playback.epoch(), clock, signal) == Status::Admitted,
                  "a fresh signal must allow playback to resume");
            playback.presented(accepted);
        };
        auto stall = [&] {
            const auto start = now;
            playback.recoverAfterTimeout(miss(), clock, timeout, foreground, workPending, queueReset);
            return now - start;
        };
        check(stall() == AdmissionTimeoutUs, "startup must not extend the first admission wait");
        present(false);
        check(stall() == AdmissionTimeoutUs && !resets,
              "a non-display result cannot arm a reset loop");
        present(true);
        const auto isolated = miss();
        now += 60000000;
        playback.recoverAfterTimeout(isolated, clock, signal, foreground, workPending, queueReset);
        const auto afterSignal = calls;
        present(true);
        check(!resets && calls == afterSignal,
              "source silence cannot cause a reset and the next frame must reuse the recovery permit");

        const auto background = miss();
        const auto beforeBackground = now;
        playback.recoverAfterTimeout(background, clock, timeout, [] { return false; }, workPending, queueReset);
        check(now == beforeBackground, "a covered window must not enter recovery");
        unsigned probes = 0;
        playback.recoverAfterTimeout(miss(), clock, timeout,
            [&] { return ++probes < RecoveryTimeouts; }, workPending, queueReset);
        check(probes == RecoveryTimeouts && !resets, "foreground loss must prevent a pending reset");

        // A background frame can time out just as focus returns. Recovery
        // first sees the foreground after the worker releases the source.
        const auto epoch = playback.epoch();
        check(playback.acquire(epoch, clock, timeout, false) == Status::Timeout,
              "a background frame still needs admission");
        const auto focusReturn = now;
        playback.recoverAfterTimeout(epoch, clock, [&](unsigned ms) {
            if (now - focusReturn >= (RecoveryTimeouts - 1) * AdmissionTimeoutUs)
                return signal(ms);
            return timeout(ms);
        }, foreground, workPending, queueReset);
        const auto afterLateSignal = calls;
        present(true);
        check(!resets && calls == afterLateSignal,
              "a wait begun in the background must not shorten the foreground recovery budget");

        probes = 0;
        uint64_t refocusedAt = 0;
        playback.recoverAfterTimeout(miss(), clock, [&](unsigned ms) {
            if (refocusedAt && now - refocusedAt >= (RecoveryTimeouts - 1) * AdmissionTimeoutUs)
                return signal(ms);
            return timeout(ms);
        }, [&] { return ++probes != RecoveryTimeouts; }, [&](unsigned ms) {
            now += ms * 1000;
            refocusedAt = now;
            return true;
        }, queueReset);
        const auto afterRefocus = calls;
        present(true);
        check(refocusedAt && !resets && calls == afterRefocus,
              "refocus must grant a fresh foreground budget and retain a late signal");

        const auto covered = miss();
        const auto beforeInterrupt = calls;
        playback.recoverAfterTimeout(covered, clock, timeout, [] { return false; },
            [&](unsigned) { playback.interrupt(false); return true; }, queueReset);
        check(!resets && calls == beforeInterrupt, "a window change must end an idle focus wait");
        const auto priorEpoch = miss();
        playback.interrupt(false);
        playback.recoverAfterTimeout(priorEpoch, clock, timeout, foreground, workPending, queueReset);
        playback.recoverAfterTimeout(miss(), clock, [&](unsigned ms) {
            playback.interrupt(false);
            return signal(ms);
        }, foreground, workPending, queueReset);
        const auto afterInterrupt = calls;
        present(true);
        check(!resets && calls == afterInterrupt,
              "a window change must interrupt recovery without losing a concurrent permit");

        check(stall() == RecoveryTimeouts * AdmissionTimeoutUs && resets == 1,
              "a single stalled frame must request reset after exactly twenty failed waits");
        check(stall() == AdmissionTimeoutUs && resets == 1,
              "a queued reset must disarm probes until playback resumes");
        present(true);
        canQueue = false;
        stall();
        canQueue = true;
        stall();
        check(resets == 3, "a failed event push must allow a bounded retry after playback resumes");

        // A full SDL event queue can drain without the decoder ever waking
        // the worker again. Recheck the permit before retrying a stale reset.
        for (bool recovered : {false, true}) {
            present(true);
            unsigned pushes = 0;
            unsigned pauses = 0;
            playback.recoverAfterTimeout(miss(), clock, [&](unsigned ms) {
                return recovered && pauses ? signal(ms) : timeout(ms);
            }, foreground, [&](unsigned ms) {
                now += ms * 1000;
                return ++pauses == 1;
            }, [&](Status) { return ++pushes == 2; });
            check(pauses == 1 && pushes == (recovered ? 1u : 2u),
                  "a rejected reset must retry while idle only if admission is still blocked");
            if (recovered) {
                const auto before = calls;
                present(true);
                check(calls == before, "a permit returned during reset backoff must be retained");
            }
            else if (pushes == 2) {
                check(stall() == AdmissionTimeoutUs, "an accepted retry must disarm further recovery");
            }
        }

        present(true);
        playback.recoverAfterTimeout(miss(), clock, [](unsigned) { return Wake::Failed; },
            foreground, workPending, [&](Status cause) {
                check(cause == Status::Failed, "a failed recovery wait must report native failure");
                ++resets;
                return true;
            });
        check(resets == 4, "a failed recovery wait must request a reset");
        present(true);
        playback.recoverAfterTimeout(miss(), clock, [&](unsigned ms) {
            playback.interrupt(true);
            return timeout(ms);
        }, foreground, workPending, queueReset);
        check(resets == 4, "shutdown must interrupt recovery without a reset");
    }
    {
        D3D11PresentPolicy::PreparedCompletion prepared;
        check(!prepared.ready(7), "an unprepared frame must have no completion proof");
        prepared.begin(7);
        check(!prepared.complete(7, false) && !prepared.ready(7),
              "a failed fence wait must never admit presentation or surface reuse");
        check(!prepared.complete(6, true) && !prepared.ready(7),
              "another frame's completion must never release the active frame");
        check(prepared.complete(7, true) && prepared.ready(7),
              "the exact successful marker must admit a nonblocking Present");
        prepared.clear();
        check(!prepared.ready(7) && !prepared.complete(7, true),
              "a completion returning after cancellation must not revive the frame");
        prepared.begin(8);
        check(!prepared.complete(7, true) && !prepared.ready(8),
              "a completion returning after replacement must not admit its successor");
        check(prepared.complete(8, true) && prepared.ready(8),
              "the replacement needs its own completed rendering marker");
    }
    {
        using D3D11PresentPolicy::FlipObservation;
        const FlipObservation freshBlank{true, true, false, true, true, 1000, 1050};
        const auto protect = [&](FlipObservation observation, uint64_t nowUs,
                                 uint64_t windowUs, bool expectedLatch,
                                 const char* message) {
            unsigned queryCalls = 0, clockCalls = 0;
            const bool latched = D3D11PresentPolicy::latch(false, false, windowUs,
                [&] { ++queryCalls; return observation; },
                [&] { ++clockCalls; return nowUs; });
            check(latched == expectedLatch, message);
            check(queryCalls == unsigned(windowUs != 0),
                  "enabled protection must make one observation without polling");
            if (!windowUs) check(clockCalls == 0,
                "explicitly disabled protection must not query the clock");
            const auto parameters = DxgiPresentParameters::adaptive(latched, allowTearing);
            const auto previousCalls = swapChain.calls;
            parameters.present(swapChain);
            check(swapChain.calls == previousCalls + 1 &&
                      swapChain.interval == unsigned(expectedLatch) &&
                      swapChain.flags == (expectedLatch ? 0U : allowTearing),
                  "uncertain scanout must submit (1,0), and only an admitted blank may submit (0,ALLOW_TEARING)");
            check(swapChain.interval == parameters.syncInterval &&
                      swapChain.flags == parameters.flags,
                  "flip protection telemetry must match the actual native parameters");
        };
        protect(freshBlank, 1100, 8333, false,
                "a fresh blank with a known retired predecessor may retain adaptive presentation");
        auto observation = freshBlank;
        observation.predecessorKnown = false;
        protect(observation, 1100, 8333, true,
                "startup or a missing predecessor ID must not permit an unsafe tearing flip");
        observation = freshBlank;
        observation.pending = true;
        protect(observation, 1100, 8333, true,
                "a pending predecessor must remain protected even when the raster reports blank");
        observation.inVerticalBlank = false;
        protect(observation, 1100, 8333, true,
                "pending work during active scanout must remain protected");
        observation.pending = false;
        protect(observation, 1100, 8333, true,
                "an accounted-for predecessor can still be actively scanning out");
        observation = freshBlank;
        observation.statisticsValid = false;
        protect(observation, 1100, 8333, true,
                "invalid or disjoint statistics must not become proof of a safe blank");
        observation = freshBlank;
        observation.inVerticalBlank = false;
        protect(observation, 1100, 8333, true,
                "active scanout must stay protected before a subsequent query failure");
        observation.rasterValid = false;
        observation.inVerticalBlank = true;
        protect(observation, 1100, 8333, true,
                "a raster failure after active scanout must not reuse a blank flag");
        // The preceding active-scanout observation and these later failures
        // must never turn into a session-wide permission to tear.
        for (int i = 0; i < 8; ++i) {
            protect(observation, 1100, 8333, true,
                    "repeated raster failures must never disable flip protection");
        }
        observation.statisticsValid = false;
        protect(observation, 1100, 8333, true,
                "missing both timing sources must select synchronized fallback");
        observation = freshBlank;
        observation.rasterQueryStartUs = 0;
        protect(observation, 1100, 8333, true,
                "a blank without an observation timestamp must remain protected");
        observation = freshBlank;
        observation.rasterQueryEndUs = 999;
        protect(observation, 1100, 8333, true,
                "a reversed query clock must not authorize tearing");
        protect(freshBlank, 1049, 8333, true,
                "a future raster observation must not authorize tearing");
        protect(freshBlank, 1250, 8333, false,
                "the 250 us total-age limit must include its exact boundary");
        protect(freshBlank, 1251, 8333, true,
                "an observation older than the 250 us cap must remain protected");
        observation = freshBlank;
        observation.rasterQueryEndUs = 1251;
        protect(observation, 1251, 8333, true,
                "a slow raster query must not produce usable phase evidence");
        observation.rasterQueryEndUs = 1160;
        protect(observation, 1260, 8333, true,
                "query duration and preemption after the query must share one total-age budget");
        protect(freshBlank, 2000, 8333, true,
                "a stale blank after preemption must not authorize tearing");
        protect(freshBlank, 1100, 1600, false,
                "the period-relative freshness limit must include its exact boundary");
        protect(freshBlank, 1101, 1600, true,
                "a short display period must tighten freshness below the 250 us cap");
        protect(freshBlank, 1050, 15, true,
                "a nonzero protection window with no precision budget must fail closed");
        protect({}, 1100, 0, false,
                "zero must remain an explicit opt-out of native flip protection");

        for (const bool plannedLatched : {false, true}) {
            for (const bool synchronizeAll : {false, true}) {
                if (!plannedLatched && !synchronizeAll) continue;
                for (const uint64_t windowUs : {uint64_t(0), uint64_t(8333)}) {
                    unsigned queryCalls = 0, clockCalls = 0;
                    const bool latched = D3D11PresentPolicy::latch(
                        plannedLatched, synchronizeAll, windowUs,
                        [&] { ++queryCalls; return FlipObservation{}; },
                        [&] { ++clockCalls; return uint64_t(1100); });
                    check(latched && queryCalls == 0 && clockCalls == 0,
                          "planned and all-sync protection must bypass observation and clock queries even when the guard is disabled");
                    DxgiPresentParameters::adaptive(latched, allowTearing).present(swapChain);
                    check(swapChain.interval == 1 && swapChain.flags == 0,
                          "planned and all-sync branches must clear ALLOW_TEARING");
                }
            }
        }
    }
    for (const auto readyAt : {0ULL, 3000ULL, 50000ULL, 100000ULL}) {
        uint64_t now = 0;
        const auto result = D3D11FenceWait::wait(7, [&] { return now; },
            [&] { return now >= readyAt ? 7ULL : 6ULL; },
            [&](unsigned timeoutMs) { now += timeoutMs * 1000; return true; });
        check(result.status == (readyAt <= 50000 ? D3D11FenceWait::Status::Complete :
            D3D11FenceWait::Status::Timeout),
            "missing event notifications must not hide completed GPU work or admit incomplete work");
        check(now == std::min<uint64_t>(readyAt, 50000),
            "completion polling must recover promptly and retain the 50 ms total timeout");
        check(result.elapsedUs == now && result.waitCalls == now / 1000 &&
              result.stopReason == (readyAt <= 50000 ? D3D11FenceWait::StopReason::Completed :
                  D3D11FenceWait::StopReason::Deadline),
              "wait diagnostics must distinguish elapsed deadline from successful completion");
    }
    {
        uint64_t now = 0;
        unsigned calls = 0;
        const auto result = D3D11FenceWait::wait(7, [&] { return now; },
            [&] { return now >= 3000 ? 7ULL : 6ULL; },
            [&](unsigned timeoutMs) { if (calls++) now += timeoutMs * 1000; return true; });
        check(result.status == D3D11FenceWait::Status::Complete && now == 3000 && calls == 4,
              "a stale signalled event must not release a still-incomplete frame");
    }
    check(D3D11FenceWait::wait(7, [] { return 0ULL; }, [] { return 6ULL; },
          [](unsigned) { return false; }).status == D3D11FenceWait::Status::WaitFailed,
          "native wait failures must propagate");
    check(D3D11FenceWait::wait(7, [] { return 0ULL; },
          [] { return std::numeric_limits<uint64_t>::max(); },
          [](unsigned) { return true; }).status == D3D11FenceWait::Status::DeviceRemoved,
          "the device-removed fence sentinel must never count as GPU completion");
    check(D3D11FenceWait::wait(7, [] { return 0ULL; }, [] { return 6ULL; },
          [](unsigned) { return true; }).status == D3D11FenceWait::Status::Timeout,
          "stale events and a stalled clock must not loop forever");
    {
        const auto result = D3D11FenceWait::wait(7, [] { return 0ULL; }, [] { return 6ULL; },
            [](unsigned) { return true; });
        check(result.stopReason == D3D11FenceWait::StopReason::IterationLimit &&
              result.elapsedUs == 0 && result.waitCalls == 100,
              "an iteration guard must not be diagnosed as a 50 ms GPU stall");
    }
    {
        uint64_t now = 1000;
        const auto result = D3D11FenceWait::wait(7, [&] { return now; }, [] { return 6ULL; },
            [&](unsigned) { now = 999; return true; });
        check(result.status == D3D11FenceWait::Status::Timeout &&
              result.stopReason == D3D11FenceWait::StopReason::ClockReversed &&
              result.elapsedUs == 0 && result.waitCalls == 1,
              "a reversed clock must report its cause without unsigned elapsed-time underflow");
    }
    {
        uint64_t now = 0;
        const auto result = D3D11FenceWait::wait(7, [&] { return now; }, [] { return 6ULL; },
            [&](unsigned) { now += 100; return false; });
        check(result.status == D3D11FenceWait::Status::WaitFailed &&
              result.stopReason == D3D11FenceWait::StopReason::NativeWaitFailed &&
              result.elapsedUs == 100 && result.waitCalls == 1,
              "native wait failure diagnostics must count the failing call and its elapsed time");
    }
    {
        // An already completed preparation marker needs no CPU wait. Its
        // completion proof is retained through the later cadence hold.
        uint64_t now = 8000;
        const auto result = D3D11FenceWait::wait(7, [&] { return now; },
            [] { return 7ULL; },
            [&](unsigned timeoutMs) { now += timeoutMs * 1000; return true; });
        check(result.status == D3D11FenceWait::Status::Complete &&
              result.elapsedUs == 0 && result.waitCalls == 0 && now == 8000,
              "an already complete preparation marker must add no CPU wait");
    }
    {
        // Preparation waits only for its exact remaining GPU work, before
        // the worker begins its cadence hold. Present does not repeat it.
        uint64_t now = 8000;
        const auto result = D3D11FenceWait::wait(7, [&] { return now; },
            [&] { return now >= 10000 ? 7ULL : 6ULL; },
            [&](unsigned timeoutMs) { now += timeoutMs * 1000; return true; });
        check(result.status == D3D11FenceWait::Status::Complete &&
              result.elapsedUs == 2000 && result.waitCalls == 2 && now == 10000,
              "preparation must charge only the remaining exact-marker wait");
    }
    const auto submit = [&](DxgiPresentParameters parameters,
                            unsigned int interval, unsigned int flags) {
        const auto previousCalls = swapChain.calls;
        check(parameters.present(swapChain) == swapChain.result,
              "native Present result must propagate unchanged");
        check(swapChain.calls == previousCalls + 1,
              "one frame must issue exactly one native Present");
        check(swapChain.interval == interval && swapChain.flags == flags,
              "native Present received the wrong interval or flags");
        check(swapChain.interval == parameters.syncInterval &&
                  swapChain.flags == parameters.flags,
              "native arguments must match the parameters reported in telemetry");
    };

    // Switch both ways: the latched interval must not be silently replaced by
    // zero, and tearing must never carry over into a synchronized submission.
    submit(DxgiPresentParameters::adaptive(true, allowTearing), 1, 0);
    submit(DxgiPresentParameters::adaptive(false, allowTearing), 0, allowTearing);
    submit(DxgiPresentParameters::adaptive(true, allowTearing), 1, 0);

    // Preserve the legacy software-paced caller's explicit interval-zero path.
    submit({0, 0}, 0, 0);
    submit({0, allowTearing}, 0, allowTearing);

    // Both errors and non-display success statuses belong to the caller.
    swapChain.result = -1;
    submit(DxgiPresentParameters::adaptive(true, allowTearing), 1, 0);
    swapChain.result = 1;
    submit(DxgiPresentParameters::adaptive(false, allowTearing), 0, allowTearing);

    // Decode completion watcher. A scripted fence: boundary k completes at
    // completesAt[k]; each wait() advances the clock to the next wake.
    {
        struct Fence {
            std::vector<uint64_t> completesAt; // index = boundary
            uint64_t now = 0, armed = 0;
            std::vector<uint64_t> wakes;       // scripted wake times, then stop
            size_t nextWake = 0;
            uint64_t completed() const {
                uint64_t value = 0;
                for (size_t k = 1; k < completesAt.size() && completesAt[k] <= now; ++k) value = k;
                return value;
            }
        };
        const auto run = [](Fence& fence, D3D11DecodeCompletion::Log& log, bool armFails = false) {
            D3D11DecodeCompletion::watch(log, [&] { return fence.now; }, [&] { return fence.completed(); },
                [&](uint64_t value) { fence.armed = value; return !armFails; },
                [&] {
                    if (fence.nextWake >= fence.wakes.size()) return false;
                    fence.now = fence.wakes[fence.nextWake++];
                    return true;
                });
        };
        {
            // Boundaries 1 and 2 finished before the watcher started.
            Fence fence{{0, 100, 200, 5000, 9000, 9040, 30000}, 1000, 0, {5030, 9060, 9061}};
            D3D11DecodeCompletion::Log log;
            run(fence, log);
            check(log.completedUs(1) == 0 && log.completedUs(2) == 0,
                  "a boundary that finished before the watcher started has no known completion time");
            check(log.completedUs(3) == 5030,
                  "a boundary is timestamped at the wake that follows its completion");
            check(log.completedUs(4) == 9060 && log.completedUs(5) == 9060,
                  "boundaries found complete at one wake share its time");
            check(log.completedUs(6) == 0 && fence.armed == 6,
                  "an unfinished boundary stays armed and unrecorded");
        }
        {
            // A wake left over from an earlier boundary must not be recorded.
            Fence fence{{0, 5000}, 1000, 0, {2000, 3000, 5040}};
            D3D11DecodeCompletion::Log log;
            run(fence, log);
            check(log.completedUs(1) == 5040, "a stale wake must not timestamp an unfinished decode");
        }
        {
            Fence fence{{0, 5000}, 1000, 0, {5040}};
            D3D11DecodeCompletion::Log log;
            run(fence, log, true);
            check(log.completedUs(1) == 0, "a failed completion request must stop the watcher");
        }
        {
            D3D11DecodeCompletion::Log log;
            unsigned polls = 0;
            D3D11DecodeCompletion::watch(log, [] { return 7ULL; },
                [&] { return polls++ ? (std::numeric_limits<uint64_t>::max)() : 4ULL; },
                [](uint64_t) { return true; }, [] { return true; });
            check(log.completedUs(5) == 0, "the device-removed sentinel must never count as a completed decode");
        }
        {
            // After a long gap only what a reader could still ask for is kept.
            Fence fence{std::vector<uint64_t>(1001, 5000), 1000, 0, {5040}};
            fence.completesAt[0] = 0;
            D3D11DecodeCompletion::Log log;
            run(fence, log);
            check(log.completedUs(1000) == 5040 &&
                  log.completedUs(1000 - (D3D11DecodeCompletion::Log::Capacity - 1)) == 5040 &&
                  log.completedUs(1000 - D3D11DecodeCompletion::Log::Capacity) == 0,
                  "a burst of completions must stay inside the log");
        }
        {
            D3D11DecodeCompletion::Log log;
            for (uint64_t boundary = 1; boundary <= D3D11DecodeCompletion::Log::Capacity + 1; ++boundary)
                log.record(boundary, 1000 + boundary);
            check(log.completedUs(1) == 0 && log.completedUs(2) == 1002 &&
                  log.completedUs(D3D11DecodeCompletion::Log::Capacity + 1) == 1001 + D3D11DecodeCompletion::Log::Capacity,
                  "the log must retain the newest completions and forget the oldest");
            check(log.completedUs(0) == 0, "boundary zero means no boundary was captured");
            log.clear();
            check(log.completedUs(2) == 0, "a cleared log must not answer for an earlier device");
        }
        check(D3D11DecodeCompletion::resolve(4000, false, 9000) == 4000,
              "a frame that finished before the worker asked must use the watcher's time");
        check(D3D11DecodeCompletion::resolve(0, false, 9000) == 0,
              "a frame that had already finished is unknown without the watcher");
        check(D3D11DecodeCompletion::resolve(0, true, 9000) == 9000,
              "a frame the worker waited for on the fence event finished at that wake");
        check(D3D11DecodeCompletion::resolve(8990, true, 9000) == 8990,
              "the earlier of the watcher's and the worker's wake is the completion");
        check(D3D11DecodeCompletion::resolve(9500, false, 9000) == 0,
              "a completion later than the present cannot be the frame's completion");
    }
    return failures == 0 ? 0 : 1;
}
