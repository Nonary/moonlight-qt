// SPDX-License-Identifier: GPL-3.0-or-later
#include "steamdecksdl.h"

#if HAVE_STEAM_DECK_MOTION

#include <SDL_hidapi.h>

#include <chrono>

namespace {

const int READ_TIMEOUT_MS = 50;          // bounds keep-alive jitter; the Deck reports every 4 ms
const uint64_t REOPEN_MS = 2000;
const uint64_t STATS_LOG_MS = 10000;
const int PROBE_TIMEOUT_MS = 100;

uint64_t nowMs()
{
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

const int HAPTIC_WRITES_PER_LOOP = 4;   // between two reads, so a burst never starves them

// The running instance for the host's haptic relay, which is a plain callback without context.
std::mutex s_ActiveMutex;
SteamDeckMotionRunner* s_Active = nullptr;

void sdlLog(const char* message)
{
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "%s", message);
}

// True when the device sends Deck state reports within the timeout (the keyboard and mouse
// interfaces share the VID/PID but stay silent).
bool sendsStateReports(SDL_hid_device* device)
{
    uint8_t report[SteamDeckMotion::REPORT_SIZE];
    SteamDeckMotion::Sample sample;
    const uint64_t deadline = nowMs() + PROBE_TIMEOUT_MS;
    while (nowMs() < deadline) {
        int size = SDL_hid_read_timeout(device, report, sizeof(report), PROBE_TIMEOUT_MS);
        if (size < 0) return false;
        if (size > 0 && SteamDeckMotion::decodeReport(report, size, sample)) return true;
    }
    return false;
}

}

SteamDeckMotionRunner::SteamDeckMotionRunner(SteamDeckMotionLink::Features features, SteamDeckMotionLink::Sinks sinks)
    : m_Link(features, std::move(sinks))
{
    SteamDeckMotion::setLogFunction(sdlLog);
    if (SDL_hid_init() != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Steam Deck motion: SDL_hid_init() failed: %s; off for this session", SDL_GetError());
        return;
    }
    m_HidInitialized = true;

    if (!openDevice(true)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Steam Deck motion: no Steam Deck controls found (28de:1205 interface %d); off for this session",
                    SteamDeckMotion::DECK_INTERFACE);
        return;
    }
    m_Available = true;
    m_Thread = std::thread([this] { readLoop(); });
    std::lock_guard<std::mutex> lock(s_ActiveMutex);
    s_Active = this;
}

SteamDeckMotionRunner::~SteamDeckMotionRunner()
{
    {
        std::lock_guard<std::mutex> lock(s_ActiveMutex);
        if (s_Active == this) s_Active = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Stopping = true;
    }
    m_Cv.notify_all();
    m_Link.detach();
    if (m_Thread.joinable()) m_Thread.join();
    // detach() queued the haptic stop; the thread may have ended before writing it.
    uint8_t write[SteamDeckMotion::FEATURE_REPORT_SIZE];
    while (m_Device != nullptr && m_Link.nextHapticWrite(write)) {
        SDL_hid_send_feature_report(m_Device, write, sizeof(write));
    }
    closeDevice();
    if (m_HidInitialized) SDL_hid_exit();
    SteamDeckMotion::setLogFunction(nullptr);
}

bool SteamDeckMotionRunner::clSteamHaptic(uint16_t controllerNumber, uint8_t length, const uint8_t* report)
{
    std::lock_guard<std::mutex> lock(s_ActiveMutex);
    return s_Active != nullptr && s_Active->m_Link.steamHaptic(controllerNumber, report, length);
}

bool SteamDeckMotionRunner::openDevice(bool verbose)
{
    SDL_hid_device_info* list = SDL_hid_enumerate(SteamDeckMotion::VENDOR_VALVE, SteamDeckMotion::PRODUCT_DECK);
    for (int pass = 0; pass < 2 && m_Device == nullptr; pass++) {
        for (SDL_hid_device_info* d = list; d != nullptr && m_Device == nullptr; d = d->next) {
            if (!d->path) continue;
            // First pass: interface 2, the controller. Second pass, for a stack that reports no
            // interface number: any node of the Deck that sends state reports.
            const bool isController = d->interface_number == SteamDeckMotion::DECK_INTERFACE;
            if (pass == 0 ? !isController : (d->interface_number >= 0)) continue;

            SDL_hid_device* device = SDL_hid_open_path(d->path, 0);
            if (!device) {
                if (verbose) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                "Steam Deck motion: cannot open %s (%s); check the hidraw permissions",
                                d->path, SDL_GetError());
                }
                continue;
            }
            const bool reporting = sendsStateReports(device);
            if (!reporting && !isController) {
                SDL_hid_close(device);
                continue;
            }
            m_Device = device;
            m_Path = d->path;
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Steam Deck motion: opened %s (interface %d%s)", d->path, d->interface_number,
                        reporting ? "" : ", no state report yet");
        }
    }
    SDL_hid_free_enumeration(list);
    return m_Device != nullptr;
}

void SteamDeckMotionRunner::closeDevice()
{
    if (m_Device != nullptr) {
        SDL_hid_close(m_Device);
        m_Device = nullptr;
    }
}

bool SteamDeckMotionRunner::waitFor(uint64_t ms)
{
    std::unique_lock<std::mutex> lock(m_Mutex);
    m_Cv.wait_for(lock, std::chrono::milliseconds(ms), [this] { return m_Stopping; });
    return !m_Stopping;
}

void SteamDeckMotionRunner::readLoop()
{
    uint8_t report[SteamDeckMotion::REPORT_SIZE];
    uint8_t imuOn[SteamDeckMotion::FEATURE_REPORT_SIZE];
    const int imuOnSize = SteamDeckMotion::buildImuOnReport(imuOn, sizeof(imuOn));
    int consecutiveErrors = 0;
    uint64_t nextStatsLog = nowMs() + STATS_LOG_MS;

    for (;;) {
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            if (m_Stopping) return;
        }

        if (m_Device == nullptr) {
            if (!waitFor(REOPEN_MS)) return;
            if (openDevice(false)) consecutiveErrors = 0;
            continue;
        }

        uint64_t now = nowMs();
        if (m_Link.keepAliveDue(now)) {
            if (SDL_hid_send_feature_report(m_Device, imuOn, imuOnSize) != imuOnSize) {
                m_Link.noteKeepAliveFailed();
            }
        }

        // Host haptics, written here so only this thread touches the device. A report arrives
        // every 4 ms, so a haptic waits at most that long.
        uint8_t haptic[SteamDeckMotion::FEATURE_REPORT_SIZE];
        for (int i = 0; i < HAPTIC_WRITES_PER_LOOP && m_Link.nextHapticWrite(haptic); i++) {
            if (SDL_hid_send_feature_report(m_Device, haptic, sizeof(haptic)) != (int)sizeof(haptic)) {
                m_Link.noteHapticWriteFailed();
            }
        }

        int size = SDL_hid_read_timeout(m_Device, report, sizeof(report), READ_TIMEOUT_MS);
        now = nowMs();
        if (size > 0) {
            consecutiveErrors = 0;
            m_Link.handleReport(report, size, now);
        }
        else if (size < 0) {
            if (++consecutiveErrors >= 3) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Steam Deck motion: %s stopped answering; looking for the controls again", m_Path.c_str());
                closeDevice();
                continue;
            }
            if (!waitFor(READ_TIMEOUT_MS)) return;
        }

        if (now >= nextStatsLog) {
            nextStatsLog = now + STATS_LOG_MS;
            SteamDeckMotionLink::Stats s = m_Link.takeStats();
            if (s.gyroSent || s.accelSent || s.keepAlives || s.keepAliveFailures) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Steam Deck motion: %lu reports (%lu with the IMU off), sent %lu gyro / %lu accel, "
                            "IMU on sent %lu times (%lu failed), player %d",
                            s.reports, s.imuOffReports, s.gyroSent, s.accelSent, s.keepAlives,
                            s.keepAliveFailures, m_Link.controllerNumber());
            }
            if (s.buttonChanges || s.touchEvents) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Steam Deck extras: %lu grip/click/stick-touch changes, %lu trackpad events, player %d",
                            s.buttonChanges, s.touchEvents, m_Link.controllerNumber());
            }
            const unsigned long pulses = s.hapticPulse[0] + s.hapticPulse[1] + s.hapticPulse[2];
            const unsigned long commands = s.hapticCommand[0] + s.hapticCommand[1] + s.hapticCommand[2];
            if (s.hapticRumble || pulses || commands || s.hapticOther || s.hapticDropped || s.hapticWriteFailures) {
                // Pulse sides are 0 right, 1 left; command sides 0 left, 1 right; 2 is both.
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Steam Deck haptics: rumble %lu, pulse L/R/both %lu/%lu/%lu, command L/R/both %lu/%lu/%lu, "
                            "other %lu, dropped %lu, write failures %lu, player %d",
                            s.hapticRumble, s.hapticPulse[1], s.hapticPulse[0], s.hapticPulse[2],
                            s.hapticCommand[0], s.hapticCommand[1], s.hapticCommand[2],
                            s.hapticOther, s.hapticDropped, s.hapticWriteFailures, m_Link.controllerNumber());
            }
        }
    }
}

#endif
