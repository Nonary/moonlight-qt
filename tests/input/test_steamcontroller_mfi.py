#!/usr/bin/env python3
"""Exercise streaming controller admission against fake SDL devices."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


def function(source, name):
    start = source.rindex("\n", 0, source.index(name)) + 1
    end = source.index("\n}", start) + 2
    return source[start:end]


FIXTURE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <vector>

#define SDL_VERSION_ATLEAST(a, b, c) 1
#define HAVE_STEAM_CONTROLLER_DRIVER 1
#define SDL_assert assert
#define SDL_memset std::memset
#define SDL_strcmp std::strcmp
#define Q_UNUSED(x) (void)x

constexpr int MAX_GAMEPADS = 16;
constexpr int SDL_CONTROLLERDEVICEADDED = 1, SDL_CONTROLLERDEVICEREMOVED = 2;
constexpr int SDL_CONTROLLER_TYPE_PS3 = 3, SDL_CONTROLLER_TYPE_PS4 = 4, SDL_CONTROLLER_TYPE_PS5 = 5;
constexpr int SDL_CONTROLLER_BUTTON_TOUCHPAD = 0, SDL_CONTROLLER_BINDTYPE_NONE = 0;
constexpr int SDL_LOG_CATEGORY_APPLICATION = 0, SDL_JOYSTICK_POWER_UNKNOWN = 0, LI_CTYPE_PS = 1;
constexpr uint32_t ML_HAPTIC_GC_RUMBLE = 1, ML_HAPTIC_GC_TRIGGER_RUMBLE = 2;
namespace Qt { enum CaseSensitivity { CaseInsensitive }; }
struct GuidList {
    const char* ignored = "";
    bool contains(const char* guid, Qt::CaseSensitivity) const { return strcasecmp(ignored, guid) == 0; }
};
struct SDL_JoystickGUID { uint8_t data[16] = {}; };
using SDL_JoystickID = int;
using SDL_JoystickPowerLevel = int;
struct SDL_GameController {
    const char* guid;
    const char* name;
    int type = 0;
    int opens = 0;
};
struct SDL_ControllerDeviceEvent { int type, which; };
static std::vector<SDL_GameController> devices;
static bool joysticksLocked;
inline void SDL_LockJoysticks() { assert(!joysticksLocked); joysticksLocked = true; }
inline void SDL_UnlockJoysticks() { assert(joysticksLocked); joysticksLocked = false; }
static int SDL_NumJoysticks() { return int(devices.size()); }
static bool SDL_IsGameController(int) { return true; }
static SDL_GameController* SDL_GameControllerOpen(int i) { ++devices[i].opens; return &devices[i]; }
static void SDL_GameControllerClose(SDL_GameController* c) { --c->opens; }
static SDL_GameController* SDL_GameControllerGetJoystick(SDL_GameController* c) { return c; }
static SDL_JoystickGUID SDL_JoystickGetGUID(SDL_GameController* c) {
    SDL_JoystickGUID guid;
    for (int i = 0; i < 16; ++i) {
        unsigned byte = 0;
        std::sscanf(c->guid + 2 * i, "%2x", &byte);
        guid.data[i] = uint8_t(byte);
    }
    return guid;
}
static SDL_JoystickGUID SDL_JoystickGetDeviceGUID(int i) { return SDL_JoystickGetGUID(&devices[i]); }
static void SDL_JoystickGetGUIDString(SDL_JoystickGUID guid, char* text, int size) {
    assert(size >= 33);
    for (int i = 0; i < 16; ++i) std::sprintf(text + 2 * i, "%02x", unsigned(guid.data[i]));
}
inline const char* SDL_JoystickName(SDL_GameController* c) { return c->name; }
inline const char* SDL_JoystickNameForIndex(int i) { assert(joysticksLocked); return devices[i].name; }
static int SDL_GameControllerTypeForIndex(int i) { return devices[i].type; }
static int SDL_GameControllerGetType(SDL_GameController* c) { return c->type; }
static int SDL_JoystickInstanceID(SDL_GameController* c) { return int(c - devices.data()); }
static const char* SDL_GameControllerName(SDL_GameController* c) { return c->name; }
static const char* SDL_GameControllerMapping(SDL_GameController*) { return nullptr; }
static int SDL_GameControllerGetVendor(SDL_GameController*) { return 0; }
static int SDL_GameControllerGetProduct(SDL_GameController*) { return 0; }
static bool SDL_GameControllerHasRumble(SDL_GameController*) { return false; }
static bool SDL_GameControllerHasRumbleTriggers(SDL_GameController*) { return false; }
static int SDL_JoystickCurrentPowerLevel(SDL_GameController*) { return SDL_JOYSTICK_POWER_UNKNOWN; }
struct ButtonBind { int bindType; };
static ButtonBind SDL_GameControllerGetBindForButton(SDL_GameController*, int) { return {0}; }
static const char* SDL_GetError() { return ""; }
static void SDL_LogInfo(int, const char*, ...) {}
static void SDL_LogWarn(int, const char*, ...) {}
static void SDL_LogError(int, const char*, ...) {}
static void SDL_PumpEvents() {}
static void SDL_FlushEvent(int) {}
static void SDL_RemoveTimer(int) {}
static void SDL_GameControllerSetPlayerIndex(SDL_GameController*, int) {}
static void SDL_free(void*) {}
static void LiSendMultiControllerEvent(int, int, int, int, int, int, int, int, int) {}
struct Session {
    static Session* get() { static Session session; return &session; }
    void notifyMouseEmulationMode(bool) {}
};
struct DualSenseHaptics {
    static bool attach(int, SDL_GameController*) { return false; }
    static bool speakerReady(int) { return false; }
    static void detach(int) {}
};
struct GamepadState {
    SDL_GameController* controller;
    bool steamOwned, hapticsAttached, speakerPcmAttached, clickpadButtonEmulationEnabled;
    int index, jsId, mouseEmulationTimer;
};
struct Runner { int rescans = 0; void requestRescan() { ++rescans; } };
struct SdlInputHandler {
    bool m_MultiController = true;
    bool m_SteamControllerEnabled = true;
    Runner runner;
    Runner* m_SteamController = &runner;
    GuidList m_IgnoreDeviceGuids;
    GamepadState m_GamepadState[MAX_GAMEPADS] = {};
    int m_GamepadMask = 0;
    std::vector<int> arrivals;
    void initializeControllers();
    void handleControllerDeviceEvent(SDL_ControllerDeviceEvent*);
    int getAttachedGamepadMask();
    int getAttachedPlayStationGamepadMask();
    bool isGamepadIgnored(SDL_JoystickGUID, const char*, char (&)[33]) const;
    bool isIndexedGamepadIgnored(int) const;
    void updateSteamGamepadMask() {}
    int moonlightControllerType(SDL_GameController* c) { return c->type == SDL_CONTROLLER_TYPE_PS5 ? LI_CTYPE_PS : 0; }
    void sendControllerArrival(GamepadState* state) { arrivals.push_back(state->jsId); }
    void sendGamepadBatteryState(GamepadState*, int) {}
    GamepadState* findStateForGamepad(SDL_JoystickID id);
};

@METHODS@

int main() {
    const SDL_GameController steam = {"05002854ac050000040000007ac96d04", "Steam Controller"};
    const SDL_GameController otherMfi = {"05000000ac0500000400000098986d04", "Other Gamepad"};
    const SDL_GameController otherBackend = {"05002854ac050000040000007ac90000", "Steam Controller"};
    const SDL_GameController dualSense = {"030000004c050000e60c000001000000", "DualSense", SDL_CONTROLLER_TYPE_PS5};

    devices = {steam, dualSense, otherMfi, otherBackend};
    SdlInputHandler handler;
    handler.m_GamepadMask = handler.getAttachedGamepadMask();
#ifdef Q_OS_MACOS
    assert(handler.m_GamepadMask == 7);
    assert(handler.getAttachedPlayStationGamepadMask() == 1);
    handler.initializeControllers();
    assert((handler.arrivals == std::vector<int>{1, 2, 3}));
    assert(devices[0].opens == 0 && handler.m_GamepadState[0].index == 0);

    devices = {steam};
    SdlInputHandler hotplug;
    SDL_ControllerDeviceEvent add {SDL_CONTROLLERDEVICEADDED, 0};
    hotplug.handleControllerDeviceEvent(&add);
    assert(hotplug.arrivals.empty() && devices[0].opens == 0 && hotplug.m_GamepadMask == 0);
    assert(hotplug.runner.rescans == 1);
    SDL_ControllerDeviceEvent remove {SDL_CONTROLLERDEVICEREMOVED, 0};
    hotplug.handleControllerDeviceEvent(&remove);
    assert(devices[0].opens == 0 && hotplug.m_GamepadMask == 0);

    SdlInputHandler disabled;
    disabled.m_SteamControllerEnabled = false;
    disabled.m_SteamController = nullptr;
    assert(disabled.getAttachedGamepadMask() == 1);
    disabled.handleControllerDeviceEvent(&add);
    assert((disabled.arrivals == std::vector<int>{0}));
#else
    assert(handler.m_GamepadMask == 15);
    assert(handler.getAttachedPlayStationGamepadMask() == 2);
    handler.initializeControllers();
    assert((handler.arrivals == std::vector<int>{0, 1, 2, 3}));
#endif

    devices = {otherBackend, dualSense, steam, otherMfi};
    SdlInputHandler merged;
    merged.m_MultiController = false;
    merged.m_IgnoreDeviceGuids.ignored = "05002854AC050000040000007AC90000";
    merged.m_GamepadMask = merged.getAttachedGamepadMask();
    assert(merged.m_GamepadMask == 1 && merged.getAttachedPlayStationGamepadMask() == 1);
    merged.initializeControllers();
#ifdef Q_OS_MACOS
    assert((merged.arrivals == std::vector<int>{1, 3}));
#else
    assert((merged.arrivals == std::vector<int>{1, 2, 3}));
#endif
    assert(devices[0].opens == 0);
    assert(!joysticksLocked);
}
'''


class SteamControllerMfiTests(unittest.TestCase):
    def check_platform(self, macos):
        source = (ROOT / "app/streaming/input/gamepad.cpp").read_text()
        methods = [
            "GamepadState*\nSdlInputHandler::findStateForGamepad(",
            "SdlInputHandler::initializeControllers(",
            "SdlInputHandler::handleControllerDeviceEvent(",
            "SdlInputHandler::getAttachedGamepadMask(",
            "SdlInputHandler::getAttachedPlayStationGamepadMask(",
        ]
        # The pinned source has no shared filter yet.
        if "SdlInputHandler::isGamepadIgnored(" in source:
            methods.extend(("SdlInputHandler::isGamepadIgnored(", "SdlInputHandler::isIndexedGamepadIgnored("))
        fixture = FIXTURE.replace("@METHODS@", "\n".join(function(source, name) for name in methods))
        with tempfile.TemporaryDirectory(prefix="moonlight-mfi-") as directory:
            cpp = Path(directory) / "test.cpp"
            binary = Path(directory) / "test"
            cpp.write_text(fixture)
            flags = ["-DQ_OS_MACOS"] if macos else []
            subprocess.run(shlex.split(os.environ.get("CXX", "c++")) +
                           ["-std=c++17", "-Wall", "-Wextra", "-Werror"] + flags +
                           [str(cpp), "-o", str(binary)], check=True)
            result = subprocess.run([str(binary)], cwd=directory, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_macos_streaming_admission(self):
        self.check_platform(macos=True)

    def test_other_platform_streaming_admission(self):
        self.check_platform(macos=False)
