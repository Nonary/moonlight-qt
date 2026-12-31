#include "sdl.h"

#include <Limelight.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>

// ------------------------------------------------------------------------------------------------
// Clock-drift control
//
// The host renders audio on its own clock and this PC plays it on another. Two crystals never
// tick at exactly the same rate; 10-50 ppm apart is normal. With a plain FIFO, the audio queued in
// front of the output device slowly grows when the host runs faster (sound falls further and
// further behind the picture: 15 ppm is about 53 ms per hour) or drains when it runs slower
// (periodic underruns). The old limits below only capped the growth, at roughly 80 ms.
//
// A monitor thread samples SDL's queue every millisecond and averages it over one-second windows.
// By Little's law, the time-averaged queue level divided by the sample rate is the average time a
// sample spends in the queue, so holding that average at a fixed target holds the latency
// constant. A proportional controller turns the error into a small speed correction (100 ppm per
// ms of error, at most 4000 ppm), and submitAudio() applies it by occasionally producing one frame
// fewer, or one more, from a decoded packet. That packet is resampled with a cubic (Catmull-Rom)
// interpolator, so each correction is a 0.4% speed glide lasting one packet (5 ms), not a click.
// At a typical drift that is one glide every second or two.
//
// SDL pulls a whole device period at once, and hosts send audio in bursts (often two 5 ms packets
// per 10 ms capture period), so the queue swings by those amounts even when latency is constant.
// The lowest average that never underruns on a perfectly regular network is half their sum, so
//
//     target = (device pull size + host burst size) / 2 + safety margin
//
// Both sizes are measured: pulls by the monitor (queue drops adjusted for submissions), bursts by
// submitAudio() (packets that arrive within 2 ms of each other). The margin covers network and
// scheduling jitter. It starts at ML_AUDIO_MARGIN_MS (default 5 ms) and grows by 2 ms whenever the
// queue runs dry while packets are flowing. After 15 minutes without that happening, it steps back
// toward the starting value by 0.5 ms every 5 minutes. With two nearly matched clocks, the queue's
// low point sweeps through a whole device period every several minutes (about every 11 at a 15 ppm
// mismatch), so a raised margin has to outlast that cycle to protect the next low point.
//
// Cut back a backlog by dropping whole packets, since gliding it away would take too long.
// Allow 30 ms above target or enough for the normal queue swing on large-period devices.
// When packets resume after more than 100 ms without any (the host stops sending during silence),
// prime the queue with silence up to the target to protect the first pulls.
//
// ML_AUDIO_DRIFT_CONTROL=0 restores the previous behavior.
// ------------------------------------------------------------------------------------------------

namespace {

constexpr double kGainPpmPerMs = 100.0;     // gives a time constant of about 10 s
constexpr double kMaxCorrectionPpm = 4000.0; // just under one frame per 5 ms packet
constexpr int kDefaultMarginMs = 5;
constexpr int kMarginStepMs = 2;
constexpr int kMaxMarginMs = 20;
constexpr int kMarginHoldSeconds = 900;
constexpr int kMarginDecaySeconds = 300;
constexpr int kBacklogMs = 30;
constexpr int kFallbackPeriodMs = 10;
constexpr int kHistorySeconds = 600;
constexpr int kStatsSeconds = 60;
constexpr Uint64 kRestartGapMs = 100;
constexpr Uint64 kSameBurstGapMs = 2;

// One second of 1 ms polls. Use bounded storage so the SDL thread never
// needs to allocate or grow its sample buffers after playback starts.
struct PullWindow
{
    static constexpr size_t minSamples = 3;
    std::array<int, 1000> samples;
    size_t count;
    Uint64 lastPullTime;
    Uint64 lastInterval;
    int lastPull;
    int prevLevel;
    Uint32 prevSubmitted;

    void reset(Uint64 now)
    {
        count = 0;
        lastPullTime = now;
        lastInterval = 0;
        lastPull = 0;
        prevLevel = -1;
    }

    void observe(Uint64 now, int level, Uint32 submitted)
    {
        // A device pull can coincide with a packet on every tick for minutes.
        // Add back successful writes (including glides) to recover the pull.
        if (prevLevel >= 0) {
            const int pulled = prevLevel + (int)(submitted - prevSubmitted) - level;
            if (pulled > 0) {
                lastInterval = now - lastPullTime;
                lastPullTime = now;
                lastPull = pulled;
                if (count < samples.size()) {
                    samples[count++] = pulled;
                }
            }
        }
        prevSubmitted = submitted;
        prevLevel = level;
    }

    int takeMedian()
    {
        // Keep sparse observations across averaging windows until we have
        // enough to reject a single outlier, even at two pulls per second.
        if (count < minSamples) {
            return 0;
        }
        std::nth_element(samples.begin(), samples.begin() + count / 2, samples.begin() + count);
        const int median = samples[count / 2];
        count = 0;
        return median;
    }

    int largest() const
    {
        return count ? *std::max_element(samples.begin(), samples.begin() + count) : 0;
    }
};

// Resamples one packet of interleaved float audio from inFrames to inFrames + delta frames
// (delta is +1 or -1) by sweeping the read position evenly from the first input frame to the
// last. The first and last output frames are exact copies of the first and last input frames,
// so consecutive packets stay continuous and only the interior is interpolated.
void glidePacket(const float* in, float* out, int inFrames, int channels, int delta)
{
    const int outFrames = inFrames + delta;
    const double step = (double)(inFrames - 1) / (double)(outFrames - 1);

    for (int j = 0; j < outFrames; j++) {
        const double pos = j * step;
        int k = (int)pos;
        float t = (float)(pos - k);
        if (k >= inFrames - 1) {
            k = inFrames - 1;
            t = 0.0f;
        }

        const float* p0 = in + (k > 0 ? k - 1 : 0) * channels;
        const float* p1 = in + k * channels;
        const float* p2 = in + (k + 1 < inFrames ? k + 1 : inFrames - 1) * channels;
        const float* p3 = in + (k + 2 < inFrames ? k + 2 : inFrames - 1) * channels;

        const float t2 = t * t;
        const float t3 = t2 * t;
        const float w0 = -0.5f * t3 + t2 - 0.5f * t;
        const float w1 = 1.5f * t3 - 2.5f * t2 + 1.0f;
        const float w2 = -1.5f * t3 + 2.0f * t2 + 0.5f * t;
        const float w3 = 0.5f * t3 - 0.5f * t2;

        float* o = out + j * channels;
        for (int c = 0; c < channels; c++) {
            o[c] = w0 * p0[c] + w1 * p1[c] + w2 * p2[c] + w3 * p3[c];
        }
    }
}

}

SdlAudioRenderer::SdlAudioRenderer()
    : m_AudioDevice(0),
      m_AudioBuffer(nullptr),
      m_FrameSize(0),
      m_FrameDurationMs(0),
      m_DriftControl(false),
      m_SampleRate(0),
      m_Channels(0),
      m_BytesPerFrame(0),
      m_ReportedPullFrames(0),
      m_InitialMarginFrames(0),
      m_GlideBuffer(nullptr),
      m_SilenceBuffer(nullptr),
      m_SilenceFrames(0),
      m_DriftMonitorThread(nullptr),
      m_StopDriftMonitor(false),
      m_LastPacketTime(0),
      m_QueueWritePending(false),
      m_SubmittedFrames(0),
      m_StartupBurstFrames(0),
      m_BurstFrames(0),
      m_RestartWindow(false),
      m_Underruns(0),
      m_FramesRemoved(0),
      m_FramesInserted(0),
      m_PacketsDropped(0),
      m_TargetFrames(0),
      m_QueueLimitFrames(0),
      m_CorrectionPpm(0.0f),
      m_GlideAccumulator(0.0),
      m_PrevPacketTime(0),
      m_CurrentBurstFrames(0),
      m_BurstSampleCount(0),
      m_BurstWindowStart(0)
{
    SDL_assert(!SDL_WasInit(SDL_INIT_AUDIO));

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s",
                     SDL_GetError());
        SDL_assert(SDL_WasInit(SDL_INIT_AUDIO));
    }
}

bool SdlAudioRenderer::prepareForPlayback(const OPUS_MULTISTREAM_CONFIGURATION* opusConfig)
{
    SDL_AudioSpec want, have;

    SDL_zero(want);
    want.freq = opusConfig->sampleRate;
    want.format = AUDIO_F32SYS;
    want.channels = opusConfig->channelCount;

    // On PulseAudio systems, setting a value too small can cause underruns for other
    // applications sharing this output device. We impose a floor of 480 samples (10 ms)
    // to mitigate this issue. Otherwise, we will buffer up to 3 frames of audio which
    // is 15 ms at regular 5 ms frames and 30 ms at 10 ms frames for slow connections.
    // The buffering helps avoid audio underruns due to network jitter.
    want.samples = SDL_max(480, opusConfig->samplesPerFrame * 3);

    m_FrameDurationMs = opusConfig->samplesPerFrame / (opusConfig->sampleRate / 1000);
    m_FrameSize = opusConfig->samplesPerFrame *
                  opusConfig->channelCount *
                  getAudioBufferSampleSize();

    m_AudioDevice = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (m_AudioDevice == 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to open audio device: %s",
                     SDL_GetError());
        return false;
    }

    m_AudioBuffer = SDL_malloc(m_FrameSize);
    if (m_AudioBuffer == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to allocate audio buffer");
        return false;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Desired audio buffer: %u samples (%u bytes)",
                want.samples,
                want.samples * want.channels * getAudioBufferSampleSize());

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Obtained audio buffer: %u samples (%u bytes)",
                have.samples,
                have.size);

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "SDL audio driver: %s",
                SDL_GetCurrentAudioDriver());

    m_SampleRate = opusConfig->sampleRate;
    m_Channels = opusConfig->channelCount;
    m_BytesPerFrame = opusConfig->channelCount * getAudioBufferSampleSize();

    // The glide resampler works on float samples, which is all this renderer produces.
    const char* driftEnv = SDL_getenv("ML_AUDIO_DRIFT_CONTROL");
    m_DriftControl = (driftEnv == nullptr || SDL_atoi(driftEnv) != 0) &&
                     getAudioBufferFormat() == AudioFormat::Float32NE;
    if (m_DriftControl) {
        int marginMs = kDefaultMarginMs;
        const char* marginEnv = SDL_getenv("ML_AUDIO_MARGIN_MS");
        if (marginEnv != nullptr) {
            marginMs = SDL_clamp(SDL_atoi(marginEnv), 1, kMaxMarginMs);
        }
        m_InitialMarginFrames = marginMs * m_SampleRate / 1000;

        // Use typical 10 ms periods for the initial prime. SDL's reported
        // buffer size can differ from the actual device pulls.
        const int fallback = kFallbackPeriodMs * m_SampleRate / 1000;
        m_ReportedPullFrames = have.samples ? have.samples : fallback;
        const int target = fallback + m_InitialMarginFrames;
        m_TargetFrames = target;
        m_QueueLimitFrames = queueLimitFrames(target, m_ReportedPullFrames, fallback);

        m_GlideBuffer = (float*)SDL_malloc(m_FrameSize + m_BytesPerFrame);
        m_SilenceFrames = m_SampleRate * 60 / 1000;
        m_SilenceBuffer = SDL_calloc(m_SilenceFrames, m_BytesPerFrame);
        if (m_GlideBuffer == nullptr || m_SilenceBuffer == nullptr) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to allocate audio drift control buffers");
            m_DriftControl = false;
        }
    }

    // Start playback
    SDL_PauseAudioDevice(m_AudioDevice, 0);

    if (m_DriftControl) {
        m_DriftMonitorThread = SDL_CreateThread(SdlAudioRenderer::driftMonitorThreadProc,
                                                "AudioDrift", this);
        if (m_DriftMonitorThread == nullptr) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to create audio drift monitor thread: %s",
                         SDL_GetError());
            m_DriftControl = false;
        }
    }

    if (m_DriftControl) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Audio drift control enabled: holding SDL's queue at (device pull + host burst) / 2 + %d ms",
                    m_InitialMarginFrames * 1000 / m_SampleRate);
    }
    else {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Audio drift control disabled");
    }

    return true;
}

SdlAudioRenderer::~SdlAudioRenderer()
{
    // The monitor polls the device, so it must be gone before the device is closed
    if (m_DriftMonitorThread != nullptr) {
        m_StopDriftMonitor = true;
        SDL_WaitThread(m_DriftMonitorThread, nullptr);
    }

    if (m_AudioDevice != 0) {
        // Stop playback
        SDL_PauseAudioDevice(m_AudioDevice, 1);
        SDL_CloseAudioDevice(m_AudioDevice);
    }

    if (m_AudioBuffer != nullptr) {
        SDL_free(m_AudioBuffer);
    }

    if (m_GlideBuffer != nullptr) {
        SDL_free(m_GlideBuffer);
    }

    if (m_SilenceBuffer != nullptr) {
        SDL_free(m_SilenceBuffer);
    }

    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_assert(!SDL_WasInit(SDL_INIT_AUDIO));
}

void* SdlAudioRenderer::getAudioBuffer(int*)
{
    return m_AudioBuffer;
}

int SdlAudioRenderer::queueLimitFrames(int target, int pull, int burst) const
{
    // At startup and after silence we prime to the current target. A full
    // device period and a burst can arrive before the next pull. The queue
    // check excludes the packet about to be submitted.
    const int packet = m_FrameSize / m_BytesPerFrame;
    const int swing = pull + SDL_max(0, burst - packet);
    return target + SDL_max(swing, kBacklogMs * m_SampleRate / 1000);
}

bool SdlAudioRenderer::submitAudio(int bytesWritten)
{
    if (bytesWritten == 0) {
        // Nothing to do
        return true;
    }

    // Don't queue if there's already more than 30 ms of audio data waiting
    // in Moonlight's audio queue.
    if (LiGetPendingAudioDuration() > 30) {
        if (m_DriftControl) {
            m_PacketsDropped++;
        }
        return true;
    }

    if (!m_DriftControl) {
        return submitAudioLegacy(bytesWritten);
    }

    // Our device may enter a permanent error status upon removal, so we need
    // to recreate the audio device to pick up the new default audio device.
    if (SDL_GetAudioDeviceStatus(m_AudioDevice) == SDL_AUDIO_STOPPED) {
        return false;
    }

    const Uint64 now = SDL_GetPerformanceCounter();
    const Uint64 freq = SDL_GetPerformanceFrequency();
    const Uint64 gap = m_PrevPacketTime == 0 ? UINT64_MAX : now - m_PrevPacketTime;
    m_PrevPacketTime = now;

    const int frames = bytesWritten / m_BytesPerFrame;
    const int queued = (int)(SDL_GetQueuedAudioSize(m_AudioDevice) / (Uint32)m_BytesPerFrame);

    trackBurst(frames, gap < freq * kSameBurstGapMs / 1000, now);

    if (gap > freq * kRestartGapMs / 1000) {
        // First packet, or audio resumed after the host stopped sending (it does during
        // silence). Prime the queue to the target so the first pulls can't run dry, and
        // have the monitor start a fresh measurement.
        const int target = m_TargetFrames.load(std::memory_order_relaxed);
        if (queued < target) {
            queueSilence(target - queued);
        }
        m_GlideAccumulator = 0.0;
        m_RestartWindow = true;
    }
    else if (queued == 0) {
        // SDL used up everything we had while packets were still flowing
        m_Underruns++;
    }

    m_LastPacketTime = now;
    // The device can retain a backlog even across a gap in submissions.
    // Gliding it away would take too long.
    if (queued > m_QueueLimitFrames.load(std::memory_order_relaxed)) {
        m_PacketsDropped++;
        return true;
    }

    const void* data = m_AudioBuffer;
    int bytes = bytesWritten;

    // Apply the speed correction the monitor asked for, at most one frame per packet
    if (frames >= 32) {
        // Limit the increment for long packets without losing the fractional carry.
        const double adjustment = m_CorrectionPpm.load(std::memory_order_relaxed) * 1e-6 * frames;
        m_GlideAccumulator += SDL_clamp(adjustment, -1.0, 1.0);
        int delta = 0;
        if (m_GlideAccumulator >= 1.0) {
            delta = -1;
            m_GlideAccumulator -= 1.0;
            m_FramesRemoved++;
        }
        else if (m_GlideAccumulator <= -1.0) {
            delta = 1;
            m_GlideAccumulator += 1.0;
            m_FramesInserted++;
        }

        if (delta != 0) {
            glidePacket((const float*)m_AudioBuffer, m_GlideBuffer, frames, m_Channels, delta);
            data = m_GlideBuffer;
            bytes = (frames + delta) * m_BytesPerFrame;
        }
    }

    // SDL can expose the new level before SDL_QueueAudio returns. Mark that
    // interval until the matching frame count is visible to the monitor.
    m_QueueWritePending = true;
    if (SDL_QueueAudio(m_AudioDevice, data, (Uint32)bytes) < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to queue audio sample: %s",
                     SDL_GetError());
    }
    else {
        m_SubmittedFrames += bytes / m_BytesPerFrame;
    }
    m_QueueWritePending = false;

    return true;
}

bool SdlAudioRenderer::submitAudioLegacy(int bytesWritten)
{
    // Provide backpressure on the queue to ensure too many frames don't build up
    // in SDL's audio queue, but don't wait forever to avoid a deadlock if the
    // audio device fails.
    for (int i = 0; i < 100; i++) {
        // Our device may enter a permanent error status upon removal, so we need
        // to recreate the audio device to pick up the new default audio device.
        if (SDL_GetAudioDeviceStatus(m_AudioDevice) == SDL_AUDIO_STOPPED) {
            return false;
        }

        // Only queue more samples where there is 50 ms or less in SDL's queue
        if (SDL_GetQueuedAudioSize(m_AudioDevice) / m_FrameSize * m_FrameDurationMs <= 50) {
            break;
        }

        SDL_Delay(1);
    }

    if (SDL_QueueAudio(m_AudioDevice, m_AudioBuffer, bytesWritten) < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to queue audio sample: %s",
                     SDL_GetError());
    }

    return true;
}

void SdlAudioRenderer::trackBurst(int frames, bool sameBurst, Uint64 now)
{
    // Packets that arrive within 2 ms of each other came from the same host capture period
    if (sameBurst) {
        m_CurrentBurstFrames += frames;
    }
    else {
        if (m_CurrentBurstFrames > 0 && m_BurstSampleCount < (int)SDL_arraysize(m_BurstSamples)) {
            m_BurstSamples[m_BurstSampleCount++] = m_CurrentBurstFrames;
        }
        m_CurrentBurstFrames = frames;
    }

    // Let the monitor size the queue before the next burst arrives. Bound
    // this early estimate to one packet plus the pending-audio allowance.
    if (!m_BurstFrames && m_CurrentBurstFrames > m_StartupBurstFrames) {
        m_StartupBurstFrames = SDL_min(m_CurrentBurstFrames, frames + kBacklogMs * m_SampleRate / 1000);
    }

    // Publish the median burst size once a second
    if (now - m_BurstWindowStart >= SDL_GetPerformanceFrequency()) {
        if (m_BurstSampleCount >= 10) {
            std::nth_element(m_BurstSamples,
                             m_BurstSamples + m_BurstSampleCount / 2,
                             m_BurstSamples + m_BurstSampleCount);
            m_BurstFrames = m_BurstSamples[m_BurstSampleCount / 2];
        }
        m_BurstSampleCount = 0;
        m_BurstWindowStart = now;
    }
}

void SdlAudioRenderer::queueSilence(int frames)
{
    while (frames > 0) {
        const int chunk = SDL_min(frames, m_SilenceFrames);
        if (SDL_QueueAudio(m_AudioDevice, m_SilenceBuffer, (Uint32)(chunk * m_BytesPerFrame)) < 0) {
            break;
        }
        frames -= chunk;
    }
}

int SDLCALL SdlAudioRenderer::driftMonitorThreadProc(void* context)
{
    static_cast<SdlAudioRenderer*>(context)->driftMonitorLoop();
    return 0;
}

void SdlAudioRenderer::driftMonitorLoop()
{
    const Uint64 freq = SDL_GetPerformanceFrequency();
    const double framesPerMs = m_SampleRate / 1000.0;
    const int marginStep = kMarginStepMs * m_SampleRate / 1000;
    const int marginMax = kMaxMarginMs * m_SampleRate / 1000;
    const int marginDecay = m_SampleRate / 2000;

    // Per-second medians of the device pull size and the host burst size over the last
    // 10 minutes. Keep the largest typical sizes across changes in burst and pull cadence.
    std::array<int, kHistorySeconds> pullHistory{};
    std::array<int, kHistorySeconds> burstHistory{};
    int historyPos = 0;
    const int fallback = kFallbackPeriodMs * m_SampleRate / 1000;
    // Use SDL's period if there are too few pulls to measure. Neither
    // fallback should enter the history and outlive a real measurement.
    int pullFrames = m_ReportedPullFrames;
    int burstFrames = fallback;

    PullWindow pulls;
    double levelSum;
    Uint32 levelCount;
    int levelMin;
    int levelMax;

    int marginFrames = m_InitialMarginFrames;
    Uint32 seenUnderruns = 0;

    Uint64 windowStart = SDL_GetPerformanceCounter();
    bool learningPeriod = true;
    int provisionalPull = m_ReportedPullFrames;
    int provisionalBurst = fallback;
    Uint64 lastUnderrun = windowStart;
    Uint64 lastMarginChange = windowStart;
    Uint64 lastStats = windowStart;
    double statsLevelSum = 0.0;
    Uint32 statsWindows = 0;
    int statsMin = INT_MAX;
    int statsMax = 0;
    Uint32 statsRemoved = 0;
    Uint32 statsInserted = 0;
    Uint32 statsDropped = 0;
    Uint32 statsUnderruns = 0;

    auto resetWindow = [&](Uint64 now) {
        levelSum = 0.0;
        levelCount = 0;
        levelMin = INT_MAX;
        levelMax = 0;
        windowStart = now;
    };
    resetWindow(windowStart);
    pulls.reset(windowStart);

    while (!m_StopDriftMonitor) {
        SDL_Delay(1);
        // Read the packet timestamp first. A newer packet arriving between reads must
        // not make unsigned subtraction below look like a long silence.
        const Uint64 lastPacket = m_LastPacketTime;
        const Uint64 now = SDL_GetPerformanceCounter();

        // The host stops sending during silence. Don't let the empty queue that leaves
        // behind count toward the average.
        if (m_RestartWindow.exchange(false) || lastPacket == 0 ||
            now - lastPacket > freq * kRestartGapMs / 1000) {
            if (provisionalPull != pullFrames || provisionalBurst != burstFrames) {
                provisionalPull = pullFrames;
                provisionalBurst = burstFrames;
                m_QueueLimitFrames = queueLimitFrames(m_TargetFrames, provisionalPull, burstFrames);
            }
            m_CorrectionPpm = 0.0f;
            resetWindow(now);
            pulls.reset(now);
            continue;
        }

        const Uint32 submitted = m_SubmittedFrames;
        const int level = (int)(SDL_GetQueuedAudioSize(m_AudioDevice) / (Uint32)m_BytesPerFrame);
        levelSum += level;
        levelCount++;
        levelMin = SDL_min(levelMin, level);
        levelMax = SDL_max(levelMax, level);
        // Check for an unfinished write first, then for a completed write
        // since the initial counter read. The next clean sample spans both.
        if (!m_QueueWritePending && submitted == m_SubmittedFrames) {
            pulls.observe(now, level, submitted);
        }

        // The first burst can exceed the 10 ms fallback. Use it only for
        // queue headroom, never for the target or the median history.
        if (learningPeriod) {
            const int startupBurst = m_StartupBurstFrames;
            if (startupBurst > provisionalBurst) {
                provisionalBurst = startupBurst;
                m_QueueLimitFrames = queueLimitFrames(m_TargetFrames, provisionalPull, provisionalBurst);
            }
        }

        // Allow real-time growth while learning an underreported period.
        // If the device later switches to larger pulls, the old cap can
        // truncate every measurement. Allow up to the last observed interval
        // in that case so a stalled device alone can't raise the limit.
        const bool learning = learningPeriod && pulls.count < PullWindow::minSamples;
        if (learning || pulls.lastPull > pullFrames) {
            Uint64 elapsed = SDL_min(now - pulls.lastPullTime, freq / 2);
            if (!learning) {
                elapsed = SDL_min(elapsed, pulls.lastInterval);
            }
            const int frames = (int)(elapsed * m_SampleRate / freq);
            if (frames >= provisionalPull) {
                provisionalPull = frames + fallback;
                m_QueueLimitFrames = queueLimitFrames(m_TargetFrames, provisionalPull, provisionalBurst);
            }
        }

        if (now - windowStart < freq) {
            continue;
        }

        // Once a second: update the size estimates, the margin, the target and the correction
        const int pullMedian = pulls.takeMedian();
        if (learningPeriod && !pullMedian) {
            // A long period may yield only two pulls in the first window.
            // Keep the larger observation out of the median history.
            const int largest = pulls.largest();
            pullFrames = SDL_max(pullFrames, largest);
        }
        learningPeriod = false;
        pullHistory[historyPos] = pullMedian;
        burstHistory[historyPos] = m_BurstFrames;
        historyPos = (historyPos + 1) % kHistorySeconds;
        const int maxPull = *std::max_element(pullHistory.begin(), pullHistory.end());
        const int maxBurst = *std::max_element(burstHistory.begin(), burstHistory.end());
        if (maxPull > 0) {
            pullFrames = maxPull;
        }
        if (maxBurst > 0) {
            burstFrames = maxBurst;
            provisionalBurst = burstFrames;
        }

        const Uint32 underruns = m_Underruns;
        if (underruns != seenUnderruns) {
            const Uint32 newUnderruns = underruns - seenUnderruns;
            seenUnderruns = underruns;
            lastUnderrun = now;
            lastMarginChange = now;
            if (marginFrames < marginMax) {
                marginFrames = SDL_min(marginFrames + (int)newUnderruns * marginStep, marginMax);
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Audio queue ran dry while streaming; raising the drift control margin to %.1f ms",
                            marginFrames / framesPerMs);
            }
        }
        else if (marginFrames > m_InitialMarginFrames &&
                 now - lastUnderrun >= kMarginHoldSeconds * freq &&
                 now - lastMarginChange >= kMarginDecaySeconds * freq) {
            lastMarginChange = now;
            marginFrames = SDL_max(marginFrames - marginDecay, m_InitialMarginFrames);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "No audio underruns for %d min; lowering the drift control margin to %.1f ms",
                        (int)((now - lastUnderrun) / freq / 60), marginFrames / framesPerMs);
        }

        const int halfSwing = (pullFrames + burstFrames) / 2;
        const int target = halfSwing + marginFrames;
        m_TargetFrames = target;
        provisionalPull = pullFrames;
        m_QueueLimitFrames = queueLimitFrames(target, pullFrames, provisionalBurst);

        const double average = levelSum / levelCount;
        const double correction = SDL_clamp(kGainPpmPerMs * (average - target) / framesPerMs,
                                            -kMaxCorrectionPpm, kMaxCorrectionPpm);
        m_CorrectionPpm = (float)correction;

        statsLevelSum += average;
        statsWindows++;
        statsMin = SDL_min(statsMin, levelMin);
        statsMax = SDL_max(statsMax, levelMax);
        if (now - lastStats >= kStatsSeconds * freq) {
            const Uint32 removed = m_FramesRemoved;
            const Uint32 inserted = m_FramesInserted;
            const Uint32 dropped = m_PacketsDropped;
            const Uint32 dry = m_Underruns;
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Audio drift control: queue %.1f ms avg (target %.1f, range %.1f-%.1f), "
                        "device pulls %d frames, host bursts %d frames, margin %.1f ms, correction %+.0f ppm; "
                        "since last report: %u frames removed, %u inserted, %u packets dropped, %u underruns",
                        statsLevelSum / statsWindows / framesPerMs,
                        target / framesPerMs,
                        statsMin / framesPerMs,
                        statsMax / framesPerMs,
                        pullFrames,
                        burstFrames,
                        marginFrames / framesPerMs,
                        correction,
                        removed - statsRemoved,
                        inserted - statsInserted,
                        dropped - statsDropped,
                        dry - statsUnderruns);
            statsRemoved = removed;
            statsInserted = inserted;
            statsDropped = dropped;
            statsUnderruns = dry;
            statsLevelSum = 0.0;
            statsWindows = 0;
            statsMin = INT_MAX;
            statsMax = 0;
            lastStats = now;
        }

        resetWindow(now);
    }
}

IAudioRenderer::AudioFormat SdlAudioRenderer::getAudioBufferFormat()
{
    return AudioFormat::Float32NE;
}
