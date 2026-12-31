// SPDX-License-Identifier: GPL-3.0-or-later
// Device and reader thread for the Steam Deck module (steamdeckmotion.h). SDL's hidapi
// (SDL_hid_*, SDL 2.0.18 on) opens the Deck's controller interface next to Steam, which keeps
// reading it as well; this side only reads state reports and sends the "IMU on" setting.
// Linux only: that is where the Deck's built-in controls and Steam's virtual pads live.
#pragma once

#include "SDL_compat.h"

#if SDL_VERSION_ATLEAST(2, 0, 18) && !defined(STEAM_LINK) && defined(__linux__)
#define HAVE_STEAM_DECK_MOTION 1
#else
#define HAVE_STEAM_DECK_MOTION 0
#endif

#if HAVE_STEAM_DECK_MOTION

#include "steamdeckmotion.h"

#include <SDL_hidapi.h>

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

class SteamDeckMotionRunner {
public:
    // Looks for the Deck's controls and starts the reader thread when they are there.
    SteamDeckMotionRunner(SteamDeckMotionLink::Features features, SteamDeckMotionLink::Sinks sinks);
    // Stops the thread and closes the device. Nothing is sent to the host afterwards.
    ~SteamDeckMotionRunner();

    // The Deck's controller interface was found at start-up (the thread reopens it if it goes).
    bool available() const { return m_Available; }
    SteamDeckMotionLink& link() { return m_Link; }

    // The host's Steam haptic relay (moonlight-common-c's thread): hands the report to the
    // running instance's link. False when it is not for the Deck's pad, so Session offers it to
    // the Steam Controller (2026) driver instead.
    static bool clSteamHaptic(uint16_t controllerNumber, uint8_t length, const uint8_t* report);

private:
    bool openDevice(bool verbose);
    void closeDevice();
    void readLoop();
    bool waitFor(uint64_t ms);   // false once stopping

    SteamDeckMotionLink m_Link;
    SDL_hid_device* m_Device = nullptr;
    std::string m_Path;
    bool m_HidInitialized = false;
    bool m_Available = false;

    std::mutex m_Mutex;
    std::condition_variable m_Cv;
    bool m_Stopping = false;
    std::thread m_Thread;
};

#endif
