#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

// Admission is queue capacity, never scanout/blanking evidence. Only the render
// worker acquires/consumes a permit; interruption is safe on the UI/owner thread.
namespace DxgiWaitable {
constexpr unsigned MaximumFrameLatency = 2;
constexpr uint64_t AdmissionTimeoutUs = 50000;
// VRR display: composition paces a below-refresh stream unless overridden,
// as before fixed refresh shared the adaptive buffer.
inline bool vrrCompositionRequested(int streamFps, int displayHz, bool synchronizedDxgi,
                                    const char* overrideValue)
{
    if (overrideValue && std::strcmp(overrideValue, "0") == 0) return false;
    if (overrideValue && std::strcmp(overrideValue, "1") == 0) return true;
    return !synchronizedDxgi && streamFps > 0 && streamFps < displayHz;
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
    void presented() { m_Held = false; }

    template<class Clock, class Wait>
    Status acquire(uint64_t expected, Clock&& clock, Wait&& wait)
    {
        const auto start = clock();
        // Both wall time and iteration bounds are needed if a clock stalls.
        for (unsigned attempt = 0; attempt < 50; ++attempt) {
            if (interrupted(expected)) return Status::Interrupted;
            if (m_Held) return Status::Admitted;
            const auto now = clock();
            if (now < start || now - start >= AdmissionTimeoutUs) return Status::Timeout;
            const auto wake = wait(1); // Never hold presentation/decode locks here.
            if (wake == Wake::Failed) return Status::Failed;
            if (wake == Wake::Signalled) {
                // Retain an acquired permit if this attempt is cancelled before
                // Present. Waiting again could strand an auto-reset signal.
                m_Held = true;
                return interrupted(expected) ? Status::Interrupted : Status::Admitted;
            }
        }
        return Status::Timeout;
    }
private:
    std::atomic<uint64_t> m_Epoch{0};
    std::atomic<bool> m_Stopping{false};
    bool m_Held = false;
};
}
