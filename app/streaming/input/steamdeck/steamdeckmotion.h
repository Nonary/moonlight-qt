// SPDX-License-Identifier: GPL-3.0-or-later
// Steam Deck built-in controls that Steam's virtual gamepad leaves out.
//
// In Game Mode, Steam hands Moonlight a virtual gamepad for the Deck's built-in controls. It
// carries the buttons, sticks and triggers exactly as the Steam Input layout maps them, but no
// motion sensors, back grips, trackpads or stick touch. This module reads those from the Deck's
// real controller (USB 28de:1205, HID interface 2, the hidraw node Steam itself reads) and
// attaches them to that virtual pad, so the host gets one controller: Steam Input's buttons plus
// the Deck's own extras. Two independent features:
//
// - Motion: the gyro and accelerometer. Steam switches the IMU off when the active layout does
//   not use the gyro and when its menu or overlay opens or closes. An always-on gyro binding in
//   the layout keeps it on; as an opt-in fallback, while the host wants motion the module
//   re-sends the firmware's "IMU on" setting (SETTING_IMU_MODE = SEND_RAW_ACCEL |
//   SEND_RAW_GYRO) once a second, at once when reports show it switched off, and every quarter
//   second while it stays off. Dolphin's Steam Deck backend and SteamDeckGyroDSU do the same.
// - Extras: the four back grips (as paddles, Xbox Elite order), both trackpads (touch position,
//   pressure and click; split onto touchpad 0 the way the Steam Controller (2026) driver sends
//   them), stick touch and the triggers' full-pull bits, using the Steam Controller extension
//   flags. A Vibepollo host with its virtual gamepad driver then emulates a Steam Controller.
// - Haptics: Steam on the host drives that virtual Steam Controller's pads with haptic output
//   reports, which the host relays to a client announcing LI_CCAP_STEAM_HAPTIC. They are
//   translated to the Deck's own haptic feature reports and played on its trackpad actuators.
//
// The controller is written to only for the opt-in IMU keep-alive and the opt-in haptics.
//
// This file is SDL-free so the decoder, pad matching and the link's rules can be tested with a
// virtual clock (tests/steamdeckmotion). steamdecksdl.h owns the device and the thread.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>

namespace SteamDeckMotion {

constexpr uint16_t VENDOR_VALVE = 0x28DE;
constexpr uint16_t PRODUCT_DECK = 0x1205;                    // built-in controls, LCD and OLED
constexpr uint16_t PRODUCT_STEAM_VIRTUAL_GAMEPAD = 0x11FF;   // when SDL has no virtual pad info
constexpr int DECK_INTERFACE = 2;                            // the vendor interface with state reports
constexpr uint16_t VENDOR_USAGE_PAGE = 0xFF00;

constexpr int REPORT_SIZE = 64;
constexpr int FEATURE_REPORT_SIZE = 65;   // report ID 0 + 64 bytes, as SDL and Dolphin send it

constexpr uint64_t KEEP_ALIVE_MS = 1000;      // re-send "IMU on" this often while motion is wanted
constexpr uint64_t IMU_OFF_RETRY_MS = 250;    // sooner when the reports say it is off
constexpr int MAX_CONTROLLERS = 16;

// Moonlight's values, kept here so this file needs no Limelight.h; input.cpp static_asserts them.
constexpr uint8_t MOTION_ACCEL = 0x01;            // LI_MOTION_TYPE_ACCEL
constexpr uint8_t MOTION_GYRO = 0x02;             // LI_MOTION_TYPE_GYRO
constexpr uint8_t TOUCH_DOWN = 0x01;              // LI_TOUCH_EVENT_DOWN
constexpr uint8_t TOUCH_UP = 0x02;                // LI_TOUCH_EVENT_UP
constexpr uint8_t TOUCH_MOVE = 0x03;              // LI_TOUCH_EVENT_MOVE
constexpr uint32_t PADDLE1 = 0x010000;            // PADDLE1_FLAG .. PADDLE4_FLAG
constexpr uint32_t PADDLE2 = 0x020000;
constexpr uint32_t PADDLE3 = 0x040000;
constexpr uint32_t PADDLE4 = 0x080000;
constexpr uint32_t TOUCHPAD_CLICK = 0x100000;     // TOUCHPAD_FLAG
// Steam Controller extension flags (steamcontrollerprotocol.h).
constexpr uint32_t LEFT_STICK_TOUCH = 0x1000000;
constexpr uint32_t RIGHT_STICK_TOUCH = 0x2000000;
constexpr uint32_t LEFT_PAD_CLICK = 0x04000000;
constexpr uint32_t RIGHT_PAD_CLICK = 0x08000000;
constexpr uint32_t LEFT_TRIGGER_CLICK = 0x10000000;
constexpr uint32_t RIGHT_TRIGGER_CLICK = 0x20000000;

// Every button flag the extras can set (for the controller arrival).
constexpr uint32_t EXTRA_BUTTONS = PADDLE1 | PADDLE2 | PADDLE3 | PADDLE4 | TOUCHPAD_CLICK
        | LEFT_STICK_TOUCH | RIGHT_STICK_TOUCH | LEFT_PAD_CLICK | RIGHT_PAD_CLICK
        | LEFT_TRIGGER_CLICK | RIGHT_TRIGGER_CLICK;

struct PadTouch {
    bool touched;
    float x, y;       // 0..1, (0,0) top left of this pad, as SDL's Steam Deck driver reports it
    float pressure;   // 0..1
};

struct Sample {
    float gyro[3];    // deg/s, in SDL's gamepad axes (what Moonlight sends for every pad)
    float accel[3];   // m/s^2, in SDL's gamepad axes
    bool imuOff;      // all six raw values are zero: the IMU is switched off
    uint32_t extraButtons;   // Moonlight flags for the grips, pad and trigger clicks, stick touch
    PadTouch pads[2];        // left, right
};

// Decodes a Deck state report (version 1.0, type 9). Returns false for anything else.
bool decodeReport(const uint8_t* report, int length, Sample& out);

// Writes the "IMU on" feature report (report ID first) and returns its length, or 0 when
// capacity is too small.
int buildImuOnReport(uint8_t* out, int capacity);

// ----- Haptics -----
// The Steam Controller (2026) haptic output reports a Vibepollo host relays (id first, exact
// lengths as steamcontrollerprotocol.h) and the Deck-era feature reports the Deck's controller
// takes for the same effects (SDL's controller_structs.h, packed, little-endian; framed like the
// IMU setting: report ID 0, type, payload length, payload). Both number the sides alike (pulse:
// 0 right, 1 left, 2 both; commands: 0 left, 1 right, 2 both; felt on a Deck OLED), so the side
// byte passes through.
constexpr uint8_t SC_HAPTIC_RUMBLE = 0x80;      // type, intensity, L speed+gain, R speed+gain
constexpr uint8_t SC_HAPTIC_PULSE = 0x81;       // side, on us, off us, repeat
constexpr uint8_t SC_HAPTIC_COMMAND = 0x82;     // side, command (0 off, 1 tick, 2 click, ...), gain dB
constexpr uint8_t SC_HAPTIC_LFO_TONE = 0x83;    // side, gain, frequency, duration ms, LFO freq, depth
constexpr uint8_t SC_HAPTIC_LOG_SWEEP = 0x84;   // side, gain, duration ms, start freq, end freq
constexpr uint8_t SC_HAPTIC_SCRIPT = 0x85;      // side, script id, gain
constexpr uint8_t DECK_HAPTIC_PULSE = 0x8F;     // ID_TRIGGER_HAPTIC_PULSE, MsgFireHapticPulse
constexpr uint8_t DECK_HAPTIC_COMMAND = 0xEA;   // ID_TRIGGER_HAPTIC_CMD, MsgTriggerHaptic
constexpr uint8_t DECK_RUMBLE = 0xEB;           // ID_TRIGGER_RUMBLE_CMD, MsgSimpleRumbleCmd
constexpr int HAPTIC_QUEUE_MAX = 32;            // writes waiting for the reader thread

enum class HapticKind : uint8_t { Rumble, Pulse, Command, Other };

struct HapticWrite {
    uint8_t report[FEATURE_REPORT_SIZE];
    HapticKind kind;
    uint8_t side;   // the report's side byte (0..2); 0 for rumble
    bool stop;      // silences what it addresses; a full queue drops other writes first
};

// Translates one host report. Returns false for an unknown id, a wrong length or a side or
// command the Deck does not have.
bool translateHaptic(const uint8_t* report, int length, HapticWrite& out);

// The writes that silence everything: both pads' pulse trains, haptic effects, rumble.
constexpr int HAPTIC_STOP_WRITES = 3;
void buildHapticStop(HapticWrite out[HAPTIC_STOP_WRITES]);

enum class PadKind {
    Other,                 // not ours: the pad has its own motion, or is not Steam's Deck pad
    DeckControls,          // Steam's virtual pad, identified by SDL as the Deck's controls
    SteamVirtualGamepad,   // a Steam virtual pad SDL could not identify (no virtual pad info)
};

// What an SDL gamepad is, from the VID/PID SDL reports and whether SDL gives it a gyro. SDL3
// reports the real device's VID/PID for Steam's virtual pads when it can read Steam's virtual
// gamepad info (the Flatpak mounts it), so Steam's pad for the Deck reads as 28de:1205 with no
// sensors, while the raw controller through SDL's own Deck driver reads 28de:1205 with them.
PadKind classifyPad(uint16_t vendorId, uint16_t productId, bool hasGyro);

using LogFunction = void (*)(const char* message);
void setLogFunction(LogFunction fn);
void logMessage(const char* format, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;

}

// The state shared by the main thread (which pad, what the host asked for, window focus, the
// pad's own state) and the reader thread (reports in, motion/touch/buttons out, when to re-send
// "IMU on"). All methods are thread-safe; the sinks are called with the link's mutex held, so
// once detach() returns nothing more is sent for the old pad, and the main thread's and the
// reader's button updates for the pad reach the host in one order.
class SteamDeckMotionLink {
public:
    struct Features {
        bool motion = true;
        bool extras = false;
        bool haptics = false;
    };

    // Each is Moonlight's LiSend* call of the same shape.
    struct Sinks {
        std::function<void(uint8_t controllerNumber, uint8_t motionType, float x, float y, float z)> motion;
        std::function<void(int16_t controllerNumber, int16_t activeGamepadMask, int buttonFlags, uint8_t leftTrigger,
                           uint8_t rightTrigger, int16_t leftStickX, int16_t leftStickY, int16_t rightStickX,
                           int16_t rightStickY)> state;
        std::function<void(uint8_t controllerNumber, uint8_t eventType, uint8_t touchpadIndex, uint32_t pointerId,
                           float x, float y, float pressure)> touch;
    };

    struct Stats {
        unsigned long reports = 0;
        unsigned long imuOffReports = 0;
        unsigned long gyroSent = 0;
        unsigned long accelSent = 0;
        unsigned long keepAlives = 0;
        unsigned long keepAliveFailures = 0;
        unsigned long buttonChanges = 0;   // extras: grip/click/stick-touch changes sent
        unsigned long touchEvents = 0;     // extras: trackpad down/move/up sent
        unsigned long hapticRumble = 0;    // haptics queued, by kind; pulses and commands by side byte
        unsigned long hapticPulse[3] = {};
        unsigned long hapticCommand[3] = {};
        unsigned long hapticOther = 0;     // tones, sweeps, scripts
        unsigned long hapticDropped = 0;   // invalid, or pushed out of a full queue
        unsigned long hapticWriteFailures = 0;
    };

    SteamDeckMotionLink(Features features, Sinks sinks);

    const Features& features() const { return m_Features; }

    // ----- main thread -----
    // The pad announced as this controller number now carries the Deck's extras.
    void attach(uint8_t controllerNumber);
    // Stops sending; a gyro that was moving gets one zero sample so the aim does not drift on,
    // touches are lifted and held extras released.
    void detach();
    int controllerNumber() const;   // -1 when detached
    // The host's ConnListenerSetMotionEventState, remembered per controller number so a pad
    // attached after the request still honours it. 0 Hz turns that sensor off.
    void setRate(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz);
    // Window focus with background gamepad input off: drop motion and extras, zero a moving gyro
    // once, lift touches, release held extras.
    void setSuppressed(bool suppressed);
    // Whether keepAliveDue() switches the IMU back on (default) or leaves it entirely to Steam,
    // for a Steam Input layout with an always-on gyro binding.
    void setKeepImuOn(bool keepImuOn);
    // Every gamepad state Moonlight sends goes through here (LiSendMultiControllerEvent's
    // arguments). For the attached pad the held extras are added, and the state is remembered
    // so the reader can re-send it when only an extra changes. The mask is remembered for any pad.
    void sendPadState(int16_t controllerNumber, int16_t activeGamepadMask, int buttonFlags, uint8_t leftTrigger,
                      uint8_t rightTrigger, int16_t leftStickX, int16_t leftStickY, int16_t rightStickX,
                      int16_t rightStickY);
    // The gamepad mask changed without a state being sent for the attached pad.
    void setGamepadMask(int16_t activeGamepadMask);

    // ----- any thread (the host's haptic relay arrives on moonlight-common-c's thread) -----
    // A Steam haptic report from the host. Queues the Deck's write for the reader thread and
    // returns true when it is for the attached pad (even if it was invalid and dropped); false
    // otherwise, so the caller can offer it to the Steam Controller driver.
    bool steamHaptic(uint16_t controllerNumber, const uint8_t* report, int length);

    // ----- reader thread -----
    // The next queued haptic write (FEATURE_REPORT_SIZE bytes into out); false when none.
    bool nextHapticWrite(uint8_t* out);
    void noteHapticWriteFailed();
    void handleReport(const uint8_t* report, int length, uint64_t nowMs);
    // True when the "IMU on" report should be sent now; the call counts as the send.
    bool keepAliveDue(uint64_t nowMs);
    void noteKeepAliveFailed();
    // Counters since the last call (for the periodic log line).
    Stats takeStats();

private:
    struct PadState {
        int buttons = 0;
        uint8_t lt = 0, rt = 0;
        int16_t lsX = 0, lsY = 0, rsX = 0, rsY = 0;
    };

    void zeroGyroLocked();
    void releaseExtrasLocked();
    void setExtraButtonsLocked(uint32_t extras);
    void sendStateLocked();
    void updatePadLocked(int pad, const SteamDeckMotion::PadTouch& touch);
    void queueHapticLocked(const SteamDeckMotion::HapticWrite& write);

    const Features m_Features;
    const Sinks m_Sinks;
    mutable std::mutex m_Mutex;
    int m_Number = -1;
    bool m_Suppressed = false;
    uint16_t m_GyroPeriodMs[SteamDeckMotion::MAX_CONTROLLERS] = {};
    uint16_t m_AccelPeriodMs[SteamDeckMotion::MAX_CONTROLLERS] = {};

    bool m_GyroSent = false;            // a gyro sample went out under this attachment
    bool m_HaveLastGyro = false;
    bool m_HaveLastAccel = false;
    uint64_t m_LastGyroMs = 0;
    uint64_t m_LastAccelMs = 0;
    float m_LastGyro[3] = {};
    float m_LastAccel[3] = {};

    bool m_ImuOff = false;              // the newest report had the IMU switched off
    bool m_KeepImuOn = true;
    bool m_KeepAliveSent = false;
    uint64_t m_LastKeepAliveMs = 0;

    // Extras
    int16_t m_Mask = 0;                 // the newest gamepad mask Moonlight sent
    bool m_HavePadState = false;        // m_PadState holds the attached pad's last state
    PadState m_PadState;
    uint32_t m_ExtraButtons = 0;        // extras currently added to the pad's buttons
    bool m_Touched[2] = {};
    float m_LastTouch[2][3] = {};       // x, y, pressure last sent per pad

    // Haptics: written by the reader thread between reads, so only it touches the device
    std::deque<SteamDeckMotion::HapticWrite> m_Haptics;

    Stats m_Stats;
};
