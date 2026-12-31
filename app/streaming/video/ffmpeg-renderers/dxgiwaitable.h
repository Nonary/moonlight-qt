#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

// Admission is queue capacity, never scanout/blanking evidence. Only the render
// worker acquires/consumes a permit; interruption is safe on the UI/owner thread.
namespace DxgiWaitable {
constexpr unsigned MaximumFrameLatency = 2;
constexpr uint64_t AdmissionTimeoutUs = 50000;
// Count whole failed admissions, never time between source frames.
constexpr unsigned RecoveryTimeouts = 1000000 / AdmissionTimeoutUs;
constexpr unsigned IdlePollMs = 250;
// VRR display: composition paces a below-refresh stream unless overridden,
// as before fixed refresh shared the adaptive buffer.
inline bool vrrCompositionRequested(int streamFps, int displayHz, const char* overrideValue)
{
    if (overrideValue && std::strcmp(overrideValue, "0") == 0) return false;
    if (overrideValue && std::strcmp(overrideValue, "1") == 0) return true;
    return streamFps > 0 && streamFps < displayHz;
}
inline bool compositionRequested(bool nativePresentation, bool ultraLowLatency, bool preferTearing, const char* overrideValue)
{
    return nativePresentation && ultraLowLatency && !preferTearing &&
        !(overrideValue && std::strcmp(overrideValue, "0") == 0);
}
constexpr bool eligible(bool vrr, bool vsync, bool testOnly)
{
    return vrr && vsync && !testOnly;
}
constexpr bool useAdmission(bool waitableCreated, bool compositionActive)
{
    return waitableCreated && !compositionActive;
}
enum class Status { Admitted, Interrupted, Timeout, Failed };
enum class Wake { Signalled, Timeout, Failed };
class Admission {
public:
    uint64_t epoch() const { return m_Epoch.load(); }
    bool interrupted(uint64_t expected) const
    {
        return m_Stopping.load() || epoch() != expected;
    }
    void interrupt(bool stopping)
    {
        if (stopping) m_Stopping.store(true);
        m_Epoch.fetch_add(1);
    }
    void presented(bool accepted)
    {
        m_Held = false;
        if (accepted) m_RecoveryArmed = true;
    }

    // The first timeout dropped its source. Probe the same queue directly:
    // another decoded frame may never reach preparation. A signal belongs to
    // the next frame, even if a window change races the wake.
    template<class Clock, class Wait, class Foreground, class WaitWhileIdle, class QueueReset>
    void recoverAfterTimeout(uint64_t expected, Clock clock, Wait wait,
                             Foreground foreground, const WaitWhileIdle& waitWhileIdle,
                             QueueReset queueReset)
    {
        if (!m_RecoveryArmed) return;
        // Focus may have returned during the first wait or while the worker
        // released the skipped frame. Count only whole foreground waits.
        unsigned timeouts = m_TimeoutBeganInForeground ? 1 : 0;
        while (!interrupted(expected)) {
            // Focus changes alone do not wake the worker. While covered, let
            // new frames take precedence and restart the full timeout budget
            // on focus return even if the decoder has produced nothing.
            if (!foreground()) {
                if (!waitWhileIdle(IdlePollMs)) return;
                timeouts = 0;
                continue;
            }
            Status cause = Status::Timeout;
            if (timeouts < RecoveryTimeouts) {
                cause = acquire(expected, clock, wait);
                if (cause == Status::Timeout) {
                    ++timeouts;
                    continue;
                }
                if (cause != Status::Failed) return;
            }
            if (interrupted(expected)) return;
            if (queueReset(cause)) {
                m_RecoveryArmed = false;
                return;
            }
            // SDL's event queue can be full. Give it time to drain, then
            // revalidate the stall even if the decoder stays silent.
            if (!waitWhileIdle(IdlePollMs)) return;
            timeouts = 0;
        }
    }

    template<class Clock, class Wait>
    Status acquire(uint64_t expected, Clock&& clock, Wait&& wait, bool foregroundAtStart = true)
    {
        const auto start = clock();
        // Both wall time and iteration bounds are needed if a clock stalls.
        for (unsigned attempt = 0; attempt < 50; ++attempt) {
            if (interrupted(expected)) return Status::Interrupted;
            if (m_Held) return Status::Admitted;
            const auto now = clock();
            if (now < start || now - start >= AdmissionTimeoutUs) break;
            const auto wake = wait(1); // Never hold presentation/decode locks here.
            if (wake == Wake::Failed) return interrupted(expected) ? Status::Interrupted : Status::Failed;
            if (wake == Wake::Signalled) {
                // Retain an acquired permit if this attempt is cancelled before
                // Present. Waiting again could strand an auto-reset signal.
                m_Held = true;
                return interrupted(expected) ? Status::Interrupted : Status::Admitted;
            }
        }
        m_TimeoutBeganInForeground = foregroundAtStart;
        return interrupted(expected) ? Status::Interrupted : Status::Timeout;
    }
private:
    std::atomic<uint64_t> m_Epoch{0};
    std::atomic<bool> m_Stopping{false};
    bool m_Held = false;
    bool m_RecoveryArmed = false;
    bool m_TimeoutBeganInForeground = false;
};
}
