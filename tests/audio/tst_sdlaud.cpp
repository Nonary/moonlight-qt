#include "sdl.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace {
// Run the production monitor synchronously. Its 1 ms sleep advances both
// clocks and feeds the production submitter until the replay ends.
struct EndSimulation {};
struct Simulation {
    static constexpr int channels = 8;
    static constexpr int bytesPerFrame = channels * sizeof(float);
    int packet = 240;
    int burst = 480;
    int pull = 480;
    int changedPull = 0;
    bool stallAfterChange = false;
    int reportedPull = 0;
    int ppm = 0;
    int seconds = 120;
    bool legacy = false;
    bool interleave = false;
    bool jitter = false;
    bool twoStalls = false;
    bool silence = false;
    bool stopped = false;
    int pendingMs = 0;
    const char* margin = nullptr;

    SDL_Thread monitor{};
    SdlAudioRenderer* renderer = nullptr;
    int queued = 0;
    int inserted = 0;
    int removed = 0;
    int dropped = 0;
    int underruns = 0;
    int lateUnderruns = 0;
    int reports = 0;
    int waits = 0;
    Uint64 now = 1000000;
    int tick = 0;
    int bursts = 0;
    bool deferred = false;
    double first = 0;
    double last = 0;
    char report[512]{};

    void submitBurst() {
        ++bursts;
        for (int i = 0; i < burst; i += packet) {
            const int before = queued;
            if (!renderer->submitAudio(packet * bytesPerFrame)) std::abort();
            if (before == queued) ++dropped;
        }
    }

    void advance() {
        // Sample after any deferred writes from the preceding tick.
        if (tick && tick <= 60000) first += queued / (48.0 * 60000);
        if (tick > (seconds - 60) * 1000) last += queued / (48.0 * 60000);
        if (++tick > seconds * 1000) throw EndSimulation{};
        now = 1000000 + Uint64(tick) * 1000;
        if (changedPull && tick == 30001) pull = changedPull;
        // A power-of-two device period need not span an integer number of milliseconds.
        if (tick > 1 && (!stallAfterChange || tick <= 30001) &&
            (tick - 1) * 48 / pull != (tick - 2) * 48 / pull) {
            if (queued < pull) {
                ++underruns;
                if (tick > (seconds - 60) * 1000) ++lateUnderruns;
            }
            queued = std::max(0, queued - pull);
        }
        // A silent host sends no packets and has no backlog when it resumes.
        if (silence && tick > 30000 && tick <= 31200) {
            if (tick == 30001) bursts += 1200 * 48 / burst;
            return;
        }
        // Deliver late bursts and any waiting successors together, in order.
        for (;;) {
            int delay = 0;
            if (jitter && bursts % 50 == 49) delay = 12;
            if (twoStalls && (bursts == 10 || bursts == 20)) delay = 20;
            if (tick <= delay ||
                Uint64(tick - 1 - delay) * 48 * (1000000 + ppm) < Uint64(bursts) * burst * 1000000) break;
            if (interleave && monitor.run) {
                deferred = true;
                break;
            }
            submitBurst();
        }
    }

    void prepare(SdlAudioRenderer& audio) {
        renderer = &audio;
        OPUS_MULTISTREAM_CONFIGURATION config{48000, packet, channels};
        if (!audio.prepareForPlayback(&config)) std::abort();
        int bytes = packet * bytesPerFrame;
        auto samples = static_cast<float*>(audio.getAudioBuffer(&bytes));
        for (int i = 0; i < packet * channels; ++i) samples[i] = i / 4096.0f;
    }

    void run(const char* name) {
        SdlAudioRenderer audio;
        prepare(audio);
        try {
            if (monitor.run) monitor.run(monitor.context);
            else for (;;) advance();
        }
        catch (EndSimulation&) {}
        std::printf("%s: %.2f -> %.2f ms, removed %d inserted %d underruns %d\n",
                    name, first, last, removed, inserted, underruns);
        if (reports) std::puts(report);
    }
} sim;
int failures = 0;
void check(bool passed, const char* message) {
    if (!passed) {
        std::fprintf(stderr, "FAIL %s\n", message);
        ++failures;
    }
}
}

int LiGetPendingAudioDuration() { return sim.pendingMs; }
SDL_AudioDeviceID SDL_OpenAudioDevice(const char*, int, SDL_AudioSpec* want, SDL_AudioSpec* have, int) {
    *have = *want;
    have->samples = sim.reportedPull ? sim.reportedPull : sim.pull;
    return 1;
}
const char* SDL_getenv(const char* name) {
    if (!std::strcmp(name, "ML_AUDIO_MARGIN_MS")) return sim.margin;
    return sim.legacy ? "0" : nullptr;
}
SDL_Thread* SDL_CreateThread(int (*run)(void*), const char*, void* context) {
    sim.monitor = {run, context};
    return &sim.monitor;
}
void SDL_Delay(Uint32) {
    if (sim.monitor.run) sim.advance();
    else if (++sim.waits % 10 == 0) sim.queued -= sim.pull;
}
Uint64 SDL_GetPerformanceCounter() {
    const auto now = sim.now;
    if (sim.deferred) {
        // Packet arrives between the monitor's timestamp and its next atomic load.
        sim.deferred = false;
        ++sim.now;
        sim.submitBurst();
    }
    return now;
}
int SDL_GetAudioDeviceStatus(SDL_AudioDeviceID) { return sim.stopped ? SDL_AUDIO_STOPPED : 1; }
Uint32 SDL_GetQueuedAudioSize(SDL_AudioDeviceID) { return sim.queued * sim.bytesPerFrame; }
int SDL_QueueAudio(SDL_AudioDeviceID, const void* data, Uint32 bytes) {
    int frames = bytes / sim.bytesPerFrame;
    sim.queued += frames;
    auto samples = static_cast<const float*>(data);
    if (samples[1] == 0) return 0; // Priming silence
    if (frames == sim.packet) return 0;
    if (frames == sim.packet - 1) ++sim.removed;
    else if (frames == sim.packet + 1) ++sim.inserted;
    else std::abort();
    for (int c = 0; c < sim.channels; ++c) {
        check(samples[c] == c / 4096.0f &&
              samples[(frames - 1) * sim.channels + c] ==
              ((sim.packet - 1) * sim.channels + c) / 4096.0f, "glide endpoints");
        // A cubic interpolation of an interior linear ramp preserves its slope.
        const int j = frames / 2;
        const double pos = double(j) * (sim.packet - 1) / (frames - 1);
        check(std::abs(samples[j * sim.channels + c] - (pos * sim.channels + c) / 4096) < 1e-6,
              "interleaved glide samples");
    }
    return 0;
}
void SDL_LogInfo(int, const char* format, ...) {
    if (!std::strstr(format, "since last report")) return;
    ++sim.reports;
    va_list args;
    va_start(args, format);
    std::vsnprintf(sim.report, sizeof(sim.report), format, args);
    va_end(args);
}

static void testQueueLimits(bool legacy) {
    sim = {};
    sim.legacy = legacy;
    sim.margin = "3";
    SdlAudioRenderer audio;
    sim.prepare(audio);
    const int bytes = sim.packet * sim.bytesPerFrame;
    check(audio.submitAudio(0) && !sim.queued, "empty decode");
    sim.pendingMs = 31;
    check(audio.submitAudio(bytes) && !sim.queued, "pending queue drop");
    sim.pendingMs = 30;
    const int prime = legacy ? 0 : 13 * 48;
    check(audio.submitAudio(bytes) && sim.queued == prime + sim.packet, "startup margin");
    sim.now += 101000;
    sim.queued = 0;
    check(audio.submitAudio(bytes) && sim.queued == prime + sim.packet, "silence restart");
    // A stalled device can retain a backlog even across a gap in submissions.
    if (!legacy) {
        sim.now += 101000;
        sim.queued = 55 * 48;
        check(audio.submitAudio(bytes) && sim.queued == 55 * 48, "backlog on resume");
    }
    sim.now += 5000;
    sim.queued = 55 * 48;
    check(audio.submitAudio(bytes), "backlog handling");
    if (legacy) check(sim.waits == 10 && sim.queued == 50 * 48, "legacy backpressure");
    else check(!sim.waits && sim.queued == 55 * 48, "hard cap drop");
    sim.stopped = true;
    check(!audio.submitAudio(bytes), "stopped device requests recreation");
}

int main() {
    for (bool legacy : {true, false}) {
        testQueueLimits(legacy);
        sim = {};
        sim.legacy = legacy;
        sim.ppm = 15;
        sim.seconds = 1800;
        sim.run(legacy ? "legacy fast" : "controlled fast");
        if (legacy) check(sim.last - sim.first > 24 && !sim.removed, "legacy drift");
        else check(std::abs(sim.last - 15) < 1 && sim.removed > sim.inserted, "fast clock");
        sim = {};
        sim.legacy = legacy;
        sim.ppm = -150;
        sim.seconds = 300;
        sim.run(legacy ? "legacy slow" : "controlled slow");
        if (legacy) check(sim.underruns >= 4 && !sim.inserted, "legacy underruns");
        else check(!sim.underruns && sim.inserted > sim.removed, "slow clock");
    }

    sim = {};
    sim.interleave = true;
    sim.ppm = 150;
    sim.run("concurrent packet");
    check(sim.reports && sim.removed > sim.inserted && std::abs(sim.last - 16.5) < 1,
          "monitor progress during concurrent submissions");

    sim = {};
    sim.burst = sim.packet;
    sim.pull = 720;
    sim.reportedPull = 1440;
    sim.run("coincident pulls");
    check(std::abs(sim.last - 15) < 0.5 &&
          std::strstr(sim.report, "device pulls 720 frames, host bursts 240 frames"), "pull and burst sizes");

    sim = {};
    sim.packet = sim.burst;
    sim.pull = 1440;
    sim.ppm = 150;
    sim.run("10 ms packets");
    check(!sim.underruns && std::abs(sim.last - 26.5) < 1, "30 ms device with long packets");

    for (int pull : {48, 2048, 2880, 4096, 8192, 16384}) {
        sim = {};
        sim.pull = pull;
        sim.ppm = -15;
        sim.run("device period");
        const double target = (pull + sim.burst) / 96.0 + 5;
        check(!sim.underruns && !sim.dropped && std::abs(sim.last - target) < 0.5,
              "regular device pulls must fit without backlog drops or margin growth");
    }

    for (int pull : {4096, 16384}) {
        sim = {};
        sim.pull = pull;
        sim.reportedPull = 720;
        sim.ppm = 15;
        sim.run("underreported period");
        const double target = (pull + sim.burst) / 96.0 + 5;
        check(!sim.underruns && !sim.dropped && std::abs(sim.last - target) < 0.5,
              "startup must allow a full pull before learning its size");
    }

    for (int burst : {960, 1440}) {
        sim = {};
        sim.burst = burst;
        sim.pull = 1024;
        sim.reportedPull = 720;
        sim.run("large host bursts during startup");
        const double target = (sim.pull + burst) / 96.0 + 5;
        check(!sim.dropped && !sim.underruns && std::abs(sim.last - target) < 0.5,
              "regular bursts must fit before the first burst median is available");
    }

    sim = {};
    sim.pull = 24000;
    sim.reportedPull = 32768;
    sim.run("two pulls per second");
    check(!sim.dropped && !sim.underruns && std::abs(sim.last - 260) < 0.5 &&
          std::strstr(sim.report, "device pulls 24000 frames"),
          "sparse pulls must supersede the reported buffer size");

    for (int pull : {2880, 24000}) {
        sim = {};
        sim.changedPull = pull;
        sim.run("longer device period during playback");
        check(!sim.lateUnderruns && sim.dropped * sim.packet <= pull &&
              std::strstr(sim.report, pull == 2880 ? "device pulls 2880 frames" : "device pulls 24000 frames"),
              "the old cap must not keep truncating larger pulls");
    }

    sim = {};
    sim.changedPull = 960;
    sim.stallAfterChange = true;
    sim.run("one larger pull before a device stall");
    check(sim.dropped && sim.queued <= 55 * 48, "a stall alone must not expand the learned queue limit");

    sim = {};
    sim.pull = 2880;
    sim.silence = true;
    sim.run("resume just after a device pull");
    check(!sim.dropped && !sim.lateUnderruns && std::abs(sim.last - 40) < 0.5,
          "the measured queue limit must accommodate the resume prime");

    sim = {};
    sim.packet = sim.burst = 2880;
    sim.ppm = 150;
    sim.run("60 ms packets");
    check(sim.reports && sim.removed > sim.inserted && std::abs(sim.last - 41.5) < 1,
          "continuous packets below the restart interval keep the monitor running");

    sim = {};
    sim.burst = sim.packet;
    sim.ppm = -15;
    sim.run("late first burst measurement");
    check(std::abs(sim.last - 12.5) < 1, "initial estimate excluded from burst history");

    sim = {};
    sim.jitter = true;
    sim.run("late bursts");
    check(sim.underruns && !sim.lateUnderruns && sim.last > 15 && sim.last <= 30.5,
          "margin absorbs 2% burst jitter after adaptation");

    sim = {};
    sim.twoStalls = true;
    sim.seconds = 1261;
    sim.run("margin recovery");
    check(std::abs(sim.last - 18) < 0.5 && std::strstr(sim.report, "margin 8.0 ms"),
          "two empty queues, 15 minute hold and two decay steps");
    return failures != 0;
}
