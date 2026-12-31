#include "streaming/session.h"
#include <ControllerHaptics.h>
#include <ControllerSpeakerPcm.h>

#include <Limelight.h>
#include "SDL_compat.h"
#include "settings/mappingmanager.h"
#include "streaming/input/dualsensehaptics.h"
#include "streaming/input/gamepadstickmerge.h"
#include "streaming/input/rumbleroute.h"
#include "streaming/input/steamcontroller/steamcontrollerhost.h"
#include "streaming/input/steamdeck/steamdeckmotion.h"

#include <vector>

#include <QtMath>

// How long the Start button must be pressed to toggle mouse emulation
#define MOUSE_EMULATION_LONG_PRESS_TIME 750

// How long between polling the gamepad to send virtual mouse input
#define MOUSE_EMULATION_POLLING_INTERVAL 50

// Determines how fast the mouse will move each interval
#define MOUSE_EMULATION_MOTION_MULTIPLIER 4

// Determines the maximum motion amount before allowing movement
#define MOUSE_EMULATION_DEADZONE 2

// Haptic capabilities (in addition to those from SDL_HapticQuery())
#define ML_HAPTIC_GC_RUMBLE         (1U << 16)
#define ML_HAPTIC_SIMPLE_RUMBLE     (1U << 17)
#define ML_HAPTIC_GC_TRIGGER_RUMBLE (1U << 18)

const int SdlInputHandler::k_ButtonMap[] = {
    A_FLAG, B_FLAG, X_FLAG, Y_FLAG,
    BACK_FLAG, SPECIAL_FLAG, PLAY_FLAG,
    LS_CLK_FLAG, RS_CLK_FLAG,
    LB_FLAG, RB_FLAG,
    UP_FLAG, DOWN_FLAG, LEFT_FLAG, RIGHT_FLAG,
    MISC_FLAG,
    PADDLE1_FLAG, PADDLE2_FLAG, PADDLE3_FLAG, PADDLE4_FLAG,
    TOUCHPAD_FLAG,
};

GamepadState*
SdlInputHandler::findStateForGamepad(SDL_JoystickID id)
{
    int i;

    for (i = 0; i < MAX_GAMEPADS; i++) {
        if (!m_GamepadState[i].steamOwned && m_GamepadState[i].jsId == id) {
            SDL_assert(!m_MultiController || m_GamepadState[i].index == i);
            return &m_GamepadState[i];
        }
    }

    // We can get a spurious removal event if the device is removed
    // before or during SDL_GameControllerOpen(). This is fine to ignore.
    return nullptr;
}

void SdlInputHandler::sendGamepadState(GamepadState* state)
{
    SDL_assert(m_GamepadMask == 0x1 || m_MultiController);

    // Handle Select+PS as the clickpad button on PS4/5 controllers without a clickpad mapping
    int buttons = state->buttons;
    if (state->clickpadButtonEmulationEnabled) {
        if (state->buttons == (BACK_FLAG | SPECIAL_FLAG)) {
            buttons = MISC_FLAG;
            state->emulatedClickpadButtonDown = true;
        }
        else if (state->emulatedClickpadButtonDown) {
            buttons &= ~MISC_FLAG;
            state->emulatedClickpadButtonDown = false;
        }
    }

    unsigned char lt = state->lt;
    unsigned char rt = state->rt;
    short lsX = state->lsX;
    short lsY = state->lsY;
    short rsX = state->rsX;
    short rsY = state->rsY;

    // When in single controller mode, merge all gamepad state together
    if (!m_MultiController) {
        const auto sticks = GamepadStickMerge::select(m_GamepadState, MAX_GAMEPADS, state->index);
        lsX = sticks.left.x;
        lsY = sticks.left.y;
        rsX = sticks.right.x;
        rsY = sticks.right.y;

        for (int i = 0; i < MAX_GAMEPADS; i++) {
            if (m_GamepadState[i].index == state->index) {
                buttons |= m_GamepadState[i].buttons;
                if (lt < m_GamepadState[i].lt) {
                    lt = m_GamepadState[i].lt;
                }
                if (rt < m_GamepadState[i].rt) {
                    rt = m_GamepadState[i].rt;
                }
            }
        }
    }

    sendMultiControllerEvent(state->index,
                             m_GamepadMask,
                             buttons,
                             lt,
                             rt,
                             lsX,
                             lsY,
                             rsX,
                             rsY);
}

void SdlInputHandler::sendGamepadBatteryState(GamepadState* state, SDL_JoystickPowerLevel level)
{
    uint8_t batteryPercentage;
    uint8_t batteryState;

    // SDL's battery reporting capabilities are quite limited. Notably, we cannot
    // tell the battery level while charging (or even if a battery is present).
    // We also cannot tell the percentage of charge exactly in any case.
    switch (level)
    {
    case SDL_JOYSTICK_POWER_UNKNOWN:
        batteryState = LI_BATTERY_STATE_UNKNOWN;
        batteryPercentage = LI_BATTERY_PERCENTAGE_UNKNOWN;
        break;
    case SDL_JOYSTICK_POWER_WIRED:
        batteryState = LI_BATTERY_STATE_CHARGING;
        batteryPercentage = LI_BATTERY_PERCENTAGE_UNKNOWN;
        break;
    case SDL_JOYSTICK_POWER_EMPTY:
        batteryState = LI_BATTERY_STATE_DISCHARGING;
        batteryPercentage = 5;
        break;
    case SDL_JOYSTICK_POWER_LOW:
        batteryState = LI_BATTERY_STATE_DISCHARGING;
        batteryPercentage = 20;
        break;
    case SDL_JOYSTICK_POWER_MEDIUM:
        batteryState = LI_BATTERY_STATE_DISCHARGING;
        batteryPercentage = 50;
        break;
    case SDL_JOYSTICK_POWER_FULL:
        batteryState = LI_BATTERY_STATE_DISCHARGING;
        batteryPercentage = 90;
        break;
    default:
        return;
    }

    LiSendControllerBatteryEvent(state->index, batteryState, batteryPercentage);
}

Uint32 SdlInputHandler::mouseEmulationTimerCallback(Uint32 interval, void *param)
{
    auto gamepad = reinterpret_cast<GamepadState*>(param);

    int rawX;
    int rawY;

    // Determine which analog stick is currently receiving the strongest input
    if (abs(gamepad->lsX) + abs(gamepad->lsY) > abs(gamepad->rsX) + abs(gamepad->rsY)) {
        rawX = gamepad->lsX;
        rawY = -gamepad->lsY;
    }
    else {
        rawX = gamepad->rsX;
        rawY = -gamepad->rsY;
    }

    float deltaX;
    float deltaY;

    // Produce a base vector for mouse movement with increased speed as we deviate further from center
    deltaX = qPow(rawX / 32766.0f * MOUSE_EMULATION_MOTION_MULTIPLIER, 3);
    deltaY = qPow(rawY / 32766.0f * MOUSE_EMULATION_MOTION_MULTIPLIER, 3);

    // Enforce deadzones
    deltaX = qAbs(deltaX) > MOUSE_EMULATION_DEADZONE ? deltaX - MOUSE_EMULATION_DEADZONE : 0;
    deltaY = qAbs(deltaY) > MOUSE_EMULATION_DEADZONE ? deltaY - MOUSE_EMULATION_DEADZONE : 0;

    if (deltaX != 0 || deltaY != 0) {
        LiSendMouseMoveEvent((short)deltaX, (short)deltaY);
    }

    return interval;
}

void SdlInputHandler::handleControllerAxisEvent(SDL_ControllerAxisEvent* event)
{
    SDL_JoystickID gameControllerId = event->which;
    GamepadState* state = findStateForGamepad(gameControllerId);
    if (state == NULL) {
        return;
    }

    // Batch all pending axis motion events for this gamepad to save CPU time
    SDL_Event nextEvent;
    for (;;) {
        switch (event->axis)
        {
            case SDL_CONTROLLER_AXIS_LEFTX:
                state->lsX = event->value;
                break;
            case SDL_CONTROLLER_AXIS_LEFTY:
                // Signed values have one more negative value than
                // positive value, so inverting the sign on -32768
                // could actually cause the value to overflow and
                // wrap around to be negative again. Avoid that by
                // capping the value at 32767.
                state->lsY = -qMax(event->value, (short)-32767);
                break;
            case SDL_CONTROLLER_AXIS_RIGHTX:
                state->rsX = event->value;
                break;
            case SDL_CONTROLLER_AXIS_RIGHTY:
                state->rsY = -qMax(event->value, (short)-32767);
                break;
            case SDL_CONTROLLER_AXIS_TRIGGERLEFT:
                state->lt = (unsigned char)(event->value * 255UL / 32767);
                break;
            case SDL_CONTROLLER_AXIS_TRIGGERRIGHT:
                state->rt = (unsigned char)(event->value * 255UL / 32767);
                break;
            default:
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Unhandled controller axis: %d",
                            event->axis);
                return;
        }

        // Check for another event to batch with
        if (SDL_PeepEvents(&nextEvent, 1, SDL_PEEKEVENT, SDL_CONTROLLERAXISMOTION, SDL_CONTROLLERAXISMOTION) <= 0) {
            break;
        }

        event = &nextEvent.caxis;
        if (event->which != gameControllerId) {
            // Stop batching if a different gamepad interrupts us
            break;
        }

        // Remove the next event to batch
        SDL_PeepEvents(&nextEvent, 1, SDL_GETEVENT, SDL_CONTROLLERAXISMOTION, SDL_CONTROLLERAXISMOTION);
    }

    // Only send the gamepad state to the host if it's not in mouse emulation mode
    if (state->mouseEmulationTimer == 0) {
        sendGamepadState(state);
    }
}

void SdlInputHandler::handleControllerButtonEvent(SDL_ControllerButtonEvent* event)
{
    if (event->button >= SDL_arraysize(k_ButtonMap)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "No mapping for gamepad button: %u",
                    event->button);
        return;
    }

    GamepadState* state = findStateForGamepad(event->which);
    if (state == NULL) {
        return;
    }

    if (m_SwapFaceButtons) {
        switch (event->button) {
        case SDL_CONTROLLER_BUTTON_A:
            event->button = SDL_CONTROLLER_BUTTON_B;
            break;
        case SDL_CONTROLLER_BUTTON_B:
            event->button = SDL_CONTROLLER_BUTTON_A;
            break;
        case SDL_CONTROLLER_BUTTON_X:
            event->button = SDL_CONTROLLER_BUTTON_Y;
            break;
        case SDL_CONTROLLER_BUTTON_Y:
            event->button = SDL_CONTROLLER_BUTTON_X;
            break;
        }
    }

    if (event->state == SDL_PRESSED) {
        state->buttons |= k_ButtonMap[event->button];

        if (event->button == SDL_CONTROLLER_BUTTON_START) {
            state->lastStartDownTime = SDL_GetTicks();
        }
        else if (state->mouseEmulationTimer != 0) {
            if (event->button == SDL_CONTROLLER_BUTTON_A) {
                LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, BUTTON_LEFT);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_B) {
                LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, BUTTON_RIGHT);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_X) {
                LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, BUTTON_MIDDLE);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER) {
                LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, BUTTON_X1);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) {
                LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, BUTTON_X2);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_DPAD_UP) {
                LiSendScrollEvent(1);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_DPAD_DOWN) {
                LiSendScrollEvent(-1);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) {
                LiSendHScrollEvent(1);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_DPAD_LEFT) {
                LiSendHScrollEvent(-1);
            }
        }
    }
    else {
        state->buttons &= ~k_ButtonMap[event->button];

        if (event->button == SDL_CONTROLLER_BUTTON_START) {
            if (SDL_GetTicks() - state->lastStartDownTime > MOUSE_EMULATION_LONG_PRESS_TIME) {
                if (state->mouseEmulationTimer != 0) {
                    SDL_RemoveTimer(state->mouseEmulationTimer);
                    state->mouseEmulationTimer = 0;

                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Mouse emulation deactivated");
                    Session::get()->notifyMouseEmulationMode(false);
                }
                else if (m_GamepadMouse) {
                    // Send the start button up event to the host, since we won't do it below
                    sendGamepadState(state);

                    state->mouseEmulationTimer = SDL_AddTimer(MOUSE_EMULATION_POLLING_INTERVAL, SdlInputHandler::mouseEmulationTimerCallback, state);

                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Mouse emulation active");
                    Session::get()->notifyMouseEmulationMode(true);
                }
            }
        }
        else if (state->mouseEmulationTimer != 0) {
            if (event->button == SDL_CONTROLLER_BUTTON_A) {
                LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, BUTTON_LEFT);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_B) {
                LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, BUTTON_RIGHT);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_X) {
                LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, BUTTON_MIDDLE);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER) {
                LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, BUTTON_X1);
            }
            else if (event->button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) {
                LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, BUTTON_X2);
            }
        }
    }

    // Handle Start+Select+L1+R1 as a gamepad quit combo
    if (state->buttons == (PLAY_FLAG | BACK_FLAG | LB_FLAG | RB_FLAG) && qgetenv("NO_GAMEPAD_QUIT") != "1") {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Detected quit gamepad button combo");

        // Push a quit event to the main loop
        SDL_Event event;
        event.type = SDL_QUIT;
        event.quit.timestamp = SDL_GetTicks();
        SDL_PushEvent(&event);

        // Clear buttons down on this gamepad
        sendMultiControllerEvent(state->index, m_GamepadMask,
                                 0, 0, 0, 0, 0, 0, 0);
        return;
    }

    // Handle Select+L1+R1+X as a gamepad overlay combo
    if (state->buttons == (BACK_FLAG | LB_FLAG | RB_FLAG | X_FLAG)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Detected stats toggle gamepad combo");

        // Toggle the stats overlay
        Session::get()->getOverlayManager().setOverlayState(Overlay::OverlayDebug,
                                                            !Session::get()->getOverlayManager().isStatsEnabled());

        // Clear buttons down on this gamepad
        sendMultiControllerEvent(state->index, m_GamepadMask,
                                 0, 0, 0, 0, 0, 0, 0);
        return;
    }

    // Handle Select+L1+R1+Y (Triangle) as the frametime graph combo
    if (state->buttons == (BACK_FLAG | LB_FLAG | RB_FLAG | Y_FLAG)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Detected frametime graph toggle gamepad combo");

        Session::get()->getOverlayManager().setTimingGraphState(
            !Session::get()->getOverlayManager().isTimingGraphEnabled());

        // Clear buttons down on this gamepad
        sendMultiControllerEvent(state->index, m_GamepadMask,
                                 0, 0, 0, 0, 0, 0, 0);
        return;
    }

    // Only send the gamepad state to the host if it's not in mouse emulation mode
    if (state->mouseEmulationTimer == 0) {
        sendGamepadState(state);
    }
}

#if SDL_VERSION_ATLEAST(2, 0, 14)

void SdlInputHandler::handleControllerSensorEvent(SDL_ControllerSensorEvent* event)
{
    GamepadState* state = findStateForGamepad(event->which);
    if (state == NULL) {
        return;
    }

    switch (event->sensor) {
    case SDL_SENSOR_ACCEL:
        if (state->accelReportPeriodMs &&
                SDL_TICKS_PASSED(event->timestamp, state->lastAccelEventTime + state->accelReportPeriodMs) &&
                memcmp(event->data, state->lastAccelEventData, sizeof(event->data)) != 0) {
            memcpy(state->lastAccelEventData, event->data, sizeof(event->data));
            state->lastAccelEventTime = event->timestamp;

            LiSendControllerMotionEvent((uint8_t)state->index, LI_MOTION_TYPE_ACCEL, event->data[0], event->data[1], event->data[2]);
        }
        break;
    case SDL_SENSOR_GYRO:
        if (state->gyroReportPeriodMs &&
                SDL_TICKS_PASSED(event->timestamp, state->lastGyroEventTime + state->gyroReportPeriodMs) &&
                memcmp(event->data, state->lastGyroEventData, sizeof(event->data)) != 0) {
            memcpy(state->lastGyroEventData, event->data, sizeof(event->data));
            state->lastGyroEventTime = event->timestamp;

            // Convert rad/s to deg/s
            LiSendControllerMotionEvent((uint8_t)state->index, LI_MOTION_TYPE_GYRO,
                                        event->data[0] * 57.2957795f,
                                        event->data[1] * 57.2957795f,
                                        event->data[2] * 57.2957795f);
        }
        break;
    }
}

void SdlInputHandler::handleControllerTouchpadEvent(SDL_ControllerTouchpadEvent* event)
{
    GamepadState* state = findStateForGamepad(event->which);
    if (state == NULL) {
        return;
    }

    uint8_t eventType;
    switch (event->type) {
    case SDL_CONTROLLERTOUCHPADDOWN:
        eventType = LI_TOUCH_EVENT_DOWN;
        break;
    case SDL_CONTROLLERTOUCHPADUP:
        eventType = LI_TOUCH_EVENT_UP;
        break;
    case SDL_CONTROLLERTOUCHPADMOTION:
        eventType = LI_TOUCH_EVENT_MOVE;
        break;
    default:
        return;
    }

    LiSendControllerTouchEvent2((uint8_t)state->index, eventType,
                                (uint8_t)event->touchpad, event->finger,
                                event->x, event->y, event->pressure);
}

#endif

#if SDL_VERSION_ATLEAST(2, 24, 0)

void SdlInputHandler::handleJoystickBatteryEvent(SDL_JoyBatteryEvent* event)
{
    GamepadState* state = findStateForGamepad(event->which);
    if (state == NULL) {
        return;
    }

    sendGamepadBatteryState(state, event->level);
}

#endif

uint8_t SdlInputHandler::moonlightControllerType(SDL_GameController* controller)
{
    switch (SDL_GameControllerGetType(controller)) {
    case SDL_CONTROLLER_TYPE_XBOX360:
    case SDL_CONTROLLER_TYPE_XBOXONE:
        return LI_CTYPE_XBOX;
    case SDL_CONTROLLER_TYPE_PS3:
    case SDL_CONTROLLER_TYPE_PS4:
    case SDL_CONTROLLER_TYPE_PS5:
        return LI_CTYPE_PS;
#ifdef SDL_CONTROLLER_TYPE_STEAMDECK
    case SDL_CONTROLLER_TYPE_STEAMDECK:
        return LI_CTYPE_STEAM;
#endif
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
#if SDL_VERSION_ATLEAST(2, 24, 0)
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
#endif
        return LI_CTYPE_NINTENDO;
    default:
        return LI_CTYPE_UNKNOWN;
    }
}

void SdlInputHandler::sendControllerArrival(GamepadState* state)
{
#if SDL_VERSION_ATLEAST(2, 0, 14)
    if (state == nullptr || state->controller == nullptr) {
        return;
    }

    uint32_t supportedButtonFlags = 0;
    for (int i = 0; i < (int)SDL_arraysize(k_ButtonMap); i++) {
        if (SDL_GameControllerHasButton(state->controller, (SDL_GameControllerButton)i)) {
            supportedButtonFlags |= k_ButtonMap[i];
        }
    }

    uint32_t hapticCaps = 0;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    hapticCaps |= SDL_GameControllerHasRumble(state->controller) ? ML_HAPTIC_GC_RUMBLE : 0;
    hapticCaps |= SDL_GameControllerHasRumbleTriggers(state->controller) ? ML_HAPTIC_GC_TRIGGER_RUMBLE : 0;
#endif

    uint32_t capabilities = 0;
    if (SDL_GameControllerGetBindForAxis(state->controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT).bindType == SDL_CONTROLLER_BINDTYPE_AXIS ||
        SDL_GameControllerGetBindForAxis(state->controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT).bindType == SDL_CONTROLLER_BINDTYPE_AXIS) {
        capabilities |= LI_CCAP_ANALOG_TRIGGERS;
    }
    if (hapticCaps & ML_HAPTIC_GC_RUMBLE) {
        capabilities |= LI_CCAP_RUMBLE;
    }
    if (hapticCaps & ML_HAPTIC_GC_TRIGGER_RUMBLE) {
        capabilities |= LI_CCAP_TRIGGER_RUMBLE;
    }
    if (SDL_GameControllerGetNumTouchpads(state->controller) > 0) {
        capabilities |= LI_CCAP_TOUCHPAD;
        if (SDL_GameControllerGetNumTouchpads(state->controller) > 1) {
            capabilities |= LI_CCAP_DUAL_TOUCHPAD;
        }
    }
    if (SDL_GameControllerHasSensor(state->controller, SDL_SENSOR_ACCEL)) {
        capabilities |= LI_CCAP_ACCEL;
    }
    if (SDL_GameControllerHasSensor(state->controller, SDL_SENSOR_GYRO)) {
        capabilities |= LI_CCAP_GYRO;
    }
    if (SDL_JoystickCurrentPowerLevel(SDL_GameControllerGetJoystick(state->controller)) != SDL_JOYSTICK_POWER_UNKNOWN || SDL_VERSION_ATLEAST(2, 24, 0)) {
        capabilities |= LI_CCAP_BATTERY_STATE;
    }
    if (SDL_GameControllerHasLED(state->controller)) {
        capabilities |= LI_CCAP_RGB_LED;
    }

    uint8_t type = moonlightControllerType(state->controller);

#if HAVE_STEAM_DECK_MOTION
    if (state->deckLink && m_SteamDeckMotion != nullptr) {
        const SteamDeckMotionLink::Features& deck = m_SteamDeckMotion->link().features();
        if (deck.motion) {
            // The gyro and accelerometer come from the Deck's own controller (steamdeckmotion.h).
            capabilities |= LI_CCAP_ACCEL | LI_CCAP_GYRO;
        }
        if (deck.extras) {
            // The back grips (paddles), both trackpads (split onto touchpad 0), the pad clicks,
            // the triggers' full pull and stick touch, with the Steam Controller (2026) driver's
            // flags. LI_CCAP_SC26_BUTTONS makes a Vibepollo host with its virtual gamepad driver
            // emulate a Steam Controller; other hosts use the touchpad and drop the extensions.
            capabilities |= LI_CCAP_TOUCHPAD | LI_CCAP_STICK_TOUCH | LI_CCAP_SC26_BUTTONS;
            supportedButtonFlags |= SteamDeckMotion::EXTRA_BUTTONS;
        }
        if (deck.haptics) {
            // Steam's haptic reports for the pads (and its rumble) then come back through the host's
            // relay, and the reader plays them on the Deck's actuators (session.cpp clSteamHaptic).
            capabilities |= LI_CCAP_STEAM_HAPTIC;
        }
        // Sunshine-family hosts turn an Xbox-type pad into an Xbox 360 controller before they
        // look at motion or touchpads, which would drop them. Announce what the Deck is, a Valve
        // controller with an Xbox layout, so the host picks a pad that can carry them.
        type = LI_CTYPE_STEAM;
    }
#endif

    if (state->hapticsAttached) capabilities |= LI_CCAP_HAPTICS_PCM;
    const uint64_t speakerOwner = DualSenseHaptics::speakerOwner(state->index);
    if (state->speakerPcmAttached && speakerOwner && type == LI_CTYPE_PS)
      capabilities |= LI_CCAP_PS_SPEAKER_PCM;

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Sending controller arrival: player %d type %u caps 0x%x buttons 0x%x",
                state->index, type, capabilities, supportedButtonFlags);
    LiSendControllerSpeakerArrivalEvent(state->index, m_GamepadMask, type, supportedButtonFlags, capabilities, speakerOwner);
#else
    Q_UNUSED(state);
#endif
}

#if HAVE_STEAM_DECK_MOTION

void SdlInputHandler::attachSteamDeck(GamepadState* state)
{
    state->deckLink = false;
    if (m_SteamDeckMotion == nullptr || !m_SteamDeckMotion->available()) {
        return;
    }

    const bool hasGyro = SDL_GameControllerHasSensor(state->controller, SDL_SENSOR_GYRO);
    const SteamDeckMotion::PadKind kind = SteamDeckMotion::classifyPad(SDL_GameControllerGetVendor(state->controller),
                                                                       SDL_GameControllerGetProduct(state->controller),
                                                                       hasGyro);

    const SteamDeckMotionLink::Features& deck = m_SteamDeckMotion->link().features();
    GamepadState* current = nullptr;
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (&m_GamepadState[i] != state && m_GamepadState[i].controller != nullptr && m_GamepadState[i].deckLink) {
            current = &m_GamepadState[i];
        }
    }

    if (kind == SteamDeckMotion::PadKind::Other) {
        // In single-controller mode every pad is player 1. A pad with a gyro of its own would
        // mix two motion sources there, so it takes over the motion.
        if (deck.motion && hasGyro && current != nullptr && current->index == state->index) {
            m_SteamDeckMotion->link().detach();
            current->deckLink = false;
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Steam Deck motion: player %d now has a pad with its own gyro; the Deck's gyro is no longer sent",
                        state->index);
        }
        return;
    }
    if (current != nullptr) {
        return;   // already on Steam's pad for the Deck
    }

    for (int i = 0; i < MAX_GAMEPADS; i++) {
        const GamepadState* other = &m_GamepadState[i];
        if (other == state || other->controller == nullptr) {
            continue;
        }
        if (deck.motion && other->index == state->index && SDL_GameControllerHasSensor(other->controller, SDL_SENSOR_GYRO)) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Steam Deck motion: player %d already has a pad with its own gyro; the Deck's gyro is not sent",
                        state->index);
            return;
        }
        // Without Steam's virtual gamepad info SDL cannot tell which controller a virtual pad
        // stands for. Take one only when it is the only Steam virtual pad (the Deck's own).
        if (kind == SteamDeckMotion::PadKind::SteamVirtualGamepad &&
                SteamDeckMotion::classifyPad(SDL_GameControllerGetVendor(other->controller),
                                             SDL_GameControllerGetProduct(other->controller),
                                             SDL_GameControllerHasSensor(other->controller, SDL_SENSOR_GYRO)) ==
                    SteamDeckMotion::PadKind::SteamVirtualGamepad) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Steam Deck motion: several Steam virtual pads and no virtual gamepad info to tell which is the Deck; "
                        "the Deck's gyro is not sent");
            return;
        }
    }

    state->deckLink = true;
    m_SteamDeckMotion->link().attach((uint8_t)state->index);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Steam Deck motion: player %d gets the Deck's %s%s (%s)",
                state->index,
                deck.motion && deck.extras ? "gyro, accelerometer, back grips, trackpads and stick touch" :
                deck.motion ? "gyro and accelerometer" : "back grips, trackpads and stick touch",
                deck.haptics ? ", and plays the host's trackpad haptics" : "",
                kind == SteamDeckMotion::PadKind::DeckControls ? "Steam's pad for the Deck's controls" :
                                                                 "the only Steam virtual pad");
}

#endif

void SdlInputHandler::sendMultiControllerEvent(short controllerNumber, short activeGamepadMask, int buttonFlags,
                                               unsigned char leftTrigger, unsigned char rightTrigger,
                                               short leftStickX, short leftStickY, short rightStickX, short rightStickY)
{
#if HAVE_STEAM_DECK_MOTION
    // The link adds the Deck's held grips and clicks to its pad's state and remembers it, so a
    // grip pressed on its own is sent with the buttons Steam's pad is holding.
    if (m_SteamDeckMotion != nullptr && m_SteamDeckMotion->link().features().extras) {
        m_SteamDeckMotion->link().sendPadState(controllerNumber, activeGamepadMask, buttonFlags, leftTrigger,
                                               rightTrigger, leftStickX, leftStickY, rightStickX, rightStickY);
        return;
    }
#endif
    LiSendMultiControllerEvent(controllerNumber, activeGamepadMask, buttonFlags, leftTrigger, rightTrigger,
                               leftStickX, leftStickY, rightStickX, rightStickY);
}

void SdlInputHandler::initializeControllers()
{
    // The host uses the first arrival for a player until disconnect. In merged
    // mode announce an attached DualSense before the Deck's built-in controls.
    // Preserve enumeration order and numbering in multi-controller mode.
    SDL_PumpEvents();
    SDL_FlushEvent(SDL_CONTROLLERDEVICEADDED);
    const int count = SDL_NumJoysticks();
    for (int pass = 0; pass < (m_MultiController ? 1 : 2); ++pass) {
        for (int device = 0; device < count; ++device) {
            if (!SDL_IsGameController(device)) continue;
#if SDL_VERSION_ATLEAST(2, 0, 12)
            const bool preferred = SDL_GameControllerTypeForIndex(device) == SDL_CONTROLLER_TYPE_PS5;
#else
            const bool preferred = false;
#endif
            if (!m_MultiController && preferred != (pass == 0)) continue;
            SDL_ControllerDeviceEvent event {};
            event.type = SDL_CONTROLLERDEVICEADDED;
            event.which = device;
            handleControllerDeviceEvent(&event);
        }
    }
}

void SdlInputHandler::handleControllerDeviceEvent(SDL_ControllerDeviceEvent* event)
{
    GamepadState* state;

#if HAVE_STEAM_CONTROLLER_DRIVER
    // Hot-plug hint for the Steam Controller (2026) driver (its own devices are hidden from SDL,
    // so this mostly catches a hub or a puck arriving with other pads; the 2 s timer does the rest).
    if (m_SteamController != nullptr) {
        m_SteamController->requestRescan();
    }
#endif

    if (event->type == SDL_CONTROLLERDEVICEADDED) {
        int i;
        const char* name;
        SDL_GameController* controller;
        const char* mapping;
        char guidStr[33];
        uint32_t hapticCaps;

        controller = SDL_GameControllerOpen(event->which);
        if (controller == NULL) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to open gamepad: %s",
                         SDL_GetError());
            return;
        }

        // SDL_CONTROLLERDEVICEADDED can be reported multiple times for the same
        // gamepad in rare cases, because SDL doesn't fixup the device index in
        // the SDL_CONTROLLERDEVICEADDED event if an unopened gamepad disappears
        // before we've processed the add event.
        for (int i = 0; i < MAX_GAMEPADS; i++) {
            if (m_GamepadState[i].controller == controller) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Received duplicate add event for controller index: %d",
                            event->which);
                SDL_GameControllerClose(controller);
                return;
            }
        }

        // We used to use SDL_GameControllerGetPlayerIndex() here but that
        // can lead to strange issues due to bugs in Windows where an Xbox
        // controller will join as player 2, even though no player 1 controller
        // is connected at all. This pretty much screws any attempt to use
        // the gamepad in single player games, so just assign them in order from 0.
        i = 0;

        for (; i < MAX_GAMEPADS; i++) {
            SDL_assert(m_GamepadState[i].controller != controller);
            if (m_GamepadState[i].controller == NULL && !m_GamepadState[i].steamOwned) {
                // Found an empty slot
                break;
            }
        }

        if (i == MAX_GAMEPADS) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "No open gamepad slots found!");
            SDL_GameControllerClose(controller);
            return;
        }

        SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(controller)),
                                  guidStr, sizeof(guidStr));
        if (m_IgnoreDeviceGuids.contains(guidStr, Qt::CaseInsensitive))
        {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Skipping ignored device with GUID: %s",
                        guidStr);
            SDL_GameControllerClose(controller);
            return;
        }

        state = &m_GamepadState[i];
        if (m_MultiController) {
            state->index = i;

#if SDL_VERSION_ATLEAST(2, 0, 12)
            // This will change indicators on the controller to show the assigned
            // player index. For Xbox 360 controllers, that means updating the LED
            // ring to light up the corresponding quadrant for this player.
            SDL_GameControllerSetPlayerIndex(controller, state->index);
#endif
        }
        else {
            // Always player 1 in single controller mode
            state->index = 0;
        }

        state->controller = controller;
        state->jsId = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(state->controller));

        hapticCaps = 0;
#if SDL_VERSION_ATLEAST(2, 0, 18)
        hapticCaps |= SDL_GameControllerHasRumble(controller) ? ML_HAPTIC_GC_RUMBLE : 0;
        hapticCaps |= SDL_GameControllerHasRumbleTriggers(controller) ? ML_HAPTIC_GC_TRIGGER_RUMBLE : 0;
#elif SDL_VERSION_ATLEAST(2, 0, 9)
        // Perform a tiny rumbles to see if haptics are supported.
        // NB: We cannot use zeros for rumble intensity or SDL will not actually call the JS driver
        // and we'll get a (potentially false) success value returned.
        hapticCaps |= SDL_GameControllerRumble(controller, 1, 1, 1) == 0 ? ML_HAPTIC_GC_RUMBLE : 0;
#if SDL_VERSION_ATLEAST(2, 0, 14)
        hapticCaps |= SDL_GameControllerRumbleTriggers(controller, 1, 1, 1) == 0 ? ML_HAPTIC_GC_TRIGGER_RUMBLE : 0;
#endif
#else
        state->haptic = SDL_HapticOpenFromJoystick(SDL_GameControllerGetJoystick(state->controller));
        state->hapticEffectId = -1;
        state->hapticMethod = GAMEPAD_HAPTIC_METHOD_NONE;
        if (state->haptic != nullptr) {
            // Query for supported haptic effects
            hapticCaps = SDL_HapticQuery(state->haptic);
            hapticCaps |= SDL_HapticRumbleSupported(state->haptic) ?
                            ML_HAPTIC_SIMPLE_RUMBLE : 0;

            if ((SDL_HapticQuery(state->haptic) & SDL_HAPTIC_LEFTRIGHT) == 0) {
                if (SDL_HapticRumbleSupported(state->haptic)) {
                    if (SDL_HapticRumbleInit(state->haptic) == 0) {
                        state->hapticMethod = GAMEPAD_HAPTIC_METHOD_SIMPLERUMBLE;
                    }
                }
                if (state->hapticMethod == GAMEPAD_HAPTIC_METHOD_NONE) {
                    SDL_HapticClose(state->haptic);
                    state->haptic = nullptr;
                }
            } else {
                state->hapticMethod = GAMEPAD_HAPTIC_METHOD_LEFTRIGHT;
            }
        }
        else {
            hapticCaps = 0;
        }
#endif

        mapping = SDL_GameControllerMapping(state->controller);
        name = SDL_GameControllerName(state->controller);

        uint16_t vendorId = SDL_GameControllerGetVendor(state->controller);
        uint16_t productId = SDL_GameControllerGetProduct(state->controller);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Gamepad %d (player %d) is: %s (VID/PID: 0x%.4x/0x%.4x) (SDL type %d) (haptic capabilities: 0x%x) (mapping: %s -> %s)",
                    i,
                    state->index,
                    name != nullptr ? name : "<null>",
                    vendorId,
                    productId,
                    (int)SDL_GameControllerGetType(state->controller),
                    hapticCaps,
                    guidStr,
                    mapping != nullptr ? mapping : "<null>");
        if (mapping != nullptr) {
            SDL_free((void*)mapping);
        }

        state->hapticsAttached = DualSenseHaptics::attach(state->index, state->controller);
        state->speakerPcmAttached =
            DualSenseHaptics::speakerReady(state->index);

#if HAVE_STEAM_DECK_MOTION
        // Before the arrival below, which announces the motion this decides on.
        attachSteamDeck(state);
#endif

        // Add this gamepad to the gamepad mask
        if (m_MultiController) {
            // NB: Don't assert that it's unset here because we will already
            // have the mask set for initially attached gamepads to avoid confusing
            // apps running on the host.
            m_GamepadMask |= (1 << state->index);
        }
        else {
            SDL_assert(m_GamepadMask == 0x1);
        }
        updateSteamGamepadMask();

        SDL_JoystickPowerLevel powerLevel = SDL_JoystickCurrentPowerLevel(SDL_GameControllerGetJoystick(state->controller));

#if SDL_VERSION_ATLEAST(2, 0, 14)
        const uint8_t type = moonlightControllerType(state->controller);

        // If this is a PlayStation controller that doesn't have a touchpad button mapped,
        // we'll allow the Select+PS button combo to act as the touchpad.
        state->clickpadButtonEmulationEnabled =
            SDL_GameControllerGetBindForButton(state->controller, SDL_CONTROLLER_BUTTON_TOUCHPAD).bindType == SDL_CONTROLLER_BINDTYPE_NONE &&
            type == LI_CTYPE_PS;

        sendControllerArrival(state);
#else

        // Send an empty event to tell the PC we've arrived
        sendGamepadState(state);
#endif

        // Send a power level if it's known at this time
        if (powerLevel != SDL_JOYSTICK_POWER_UNKNOWN) {
            sendGamepadBatteryState(state, powerLevel);
        }
    }
    else if (event->type == SDL_CONTROLLERDEVICEREMOVED) {
        state = findStateForGamepad(event->which);
        if (state != NULL) {
            if (state->mouseEmulationTimer != 0) {
                Session::get()->notifyMouseEmulationMode(false);
                SDL_RemoveTimer(state->mouseEmulationTimer);
            }

            if (state->hapticsAttached) DualSenseHaptics::detach(state->index);
#if HAVE_STEAM_DECK_MOTION
            if (state->deckLink && m_SteamDeckMotion != nullptr) {
                m_SteamDeckMotion->link().detach();
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Steam Deck motion: player %d's pad is gone; the Deck's inputs are no longer sent",
                            state->index);
            }
#endif
            SDL_GameControllerClose(state->controller);

#if !SDL_VERSION_ATLEAST(2, 0, 9)
            if (state->haptic != nullptr) {
                SDL_HapticClose(state->haptic);
            }
#endif

            // Remove this from the gamepad mask in MC-mode
            if (m_MultiController) {
                SDL_assert(m_GamepadMask & (1 << state->index));
                m_GamepadMask &= ~(1 << state->index);
            }
            else {
                SDL_assert(m_GamepadMask == 0x1);
            }
            updateSteamGamepadMask();

            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Gamepad %d is gone",
                        state->index);

            // Send a final event to let the PC know this gamepad is gone
            sendMultiControllerEvent(state->index, m_GamepadMask,
                                     0, 0, 0, 0, 0, 0, 0);

            // Clear all remaining state from this slot
            SDL_memset(state, 0, sizeof(*state));
        }
    }
}

void SdlInputHandler::handleJoystickArrivalEvent(SDL_JoyDeviceEvent* event)
{
    SDL_assert(event->type == SDL_JOYDEVICEADDED);

    if (!SDL_IsGameController(event->which)) {
        char guidStr[33];
        SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(event->which),
                                  guidStr, sizeof(guidStr));
        const char* name = SDL_JoystickNameForIndex(event->which);
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Joystick discovered with no mapping: %s %s",
                    name ? name : "<UNKNOWN>",
                    guidStr);
        SDL_Joystick* joy = SDL_JoystickOpen(event->which);
        if (joy != nullptr) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Number of axes: %d | Number of buttons: %d | Number of hats: %d",
                        SDL_JoystickNumAxes(joy), SDL_JoystickNumButtons(joy),
                        SDL_JoystickNumHats(joy));
            SDL_JoystickClose(joy);
        }
        else {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Unable to open joystick for query: %s",
                        SDL_GetError());
        }
    }
}

void SdlInputHandler::rumble(unsigned short controllerNumber, unsigned short lowFreqMotor, unsigned short highFreqMotor)
{
    // Native waveform playback takes precedence over legacy rumble.
    if (DualSenseHaptics::playing(controllerNumber)) return;
    // Make sure the controller number is within our supported count
    if (controllerNumber >= MAX_GAMEPADS) {
        return;
    }

    bool steamTook = false;
#if HAVE_STEAM_CONTROLLER_DRIVER
    // A Steam Controller (2026) slot takes plain rumble as a synthesized 0x80 report on its own
    // writer, instead of SDL (which never opened it). That does not end the request: an SDL pad
    // can share its player number (single-controller mode), and it rumbles below as well.
    steamTook = SteamControllerHost::rumble(controllerNumber, lowFreqMotor, highFreqMotor);
#endif

#if SDL_VERSION_ATLEAST(2, 0, 9)
    // Host controllerNumber is the player index, not the SDL slot. In
    // single-controller mode the Deck occupies slot 0 and DualSense slot 1
    // while both report player 0, so indexing by slot would rumble the Deck.
    // RumbleRoute::sdlSlots holds that decision (PS5 pads win) so it is testable.
    std::vector<RumbleRoute::Pad> pads;
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].controller != nullptr) {
            pads.push_back({i, m_GamepadState[i].index,
                            SDL_GameControllerGetType(m_GamepadState[i].controller) == SDL_CONTROLLER_TYPE_PS5});
        }
    }
    const std::vector<int> targets = RumbleRoute::sdlSlots(pads, controllerNumber);
    const bool routed = RumbleRoute::routed(steamTook, targets);
    for (const int i : targets) {
        GamepadState* state = &m_GamepadState[i];
        if (DualSenseHaptics::playing(controllerNumber)) continue;
        const int rc = SDL_GameControllerRumble(state->controller, lowFreqMotor, highFreqMotor, 30000);

        static uint32_t lastRumbleLogMs;
        const uint32_t now = SDL_GetTicks();
        if (rc != 0 || lastRumbleLogMs == 0 || SDL_TICKS_PASSED(now, lastRumbleLogMs + 2000)) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Rumble player %d slot %d %s motors %u/%u rc %d%s",
                        controllerNumber,
                        i,
                        SDL_GameControllerName(state->controller),
                        lowFreqMotor,
                        highFreqMotor,
                        rc,
                        rc != 0 ? SDL_GetError() : "");
            lastRumbleLogMs = now;
        }
    }

    if (!routed && (lowFreqMotor | highFreqMotor) != 0) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Rumble for player %d had no matching gamepad",
                    controllerNumber);
    }
#else
    // The legacy haptics path has no player fan-out; a Steam slot that took the request is done.
    if (steamTook) {
        return;
    }
    // Check if the controller supports haptics (and if the controller exists at all)
    SDL_Haptic* haptic = m_GamepadState[controllerNumber].haptic;
    if (haptic == nullptr) {
        return;
    }

    // Stop the last effect we played
    if (m_GamepadState[controllerNumber].hapticMethod == GAMEPAD_HAPTIC_METHOD_LEFTRIGHT) {
        if (m_GamepadState[controllerNumber].hapticEffectId >= 0) {
            SDL_HapticDestroyEffect(haptic, m_GamepadState[controllerNumber].hapticEffectId);
        }
    } else if (m_GamepadState[controllerNumber].hapticMethod == GAMEPAD_HAPTIC_METHOD_SIMPLERUMBLE) {
        SDL_HapticRumbleStop(haptic);
    }

    // If this callback is telling us to stop both motors, don't bother queuing a new effect
    if (lowFreqMotor == 0 && highFreqMotor == 0) {
        return;
    }

    if (m_GamepadState[controllerNumber].hapticMethod == GAMEPAD_HAPTIC_METHOD_LEFTRIGHT) {
        SDL_HapticEffect effect;
        SDL_memset(&effect, 0, sizeof(effect));
        effect.type = SDL_HAPTIC_LEFTRIGHT;

        // The effect should last until we are instructed to stop or change it
        effect.leftright.length = SDL_HAPTIC_INFINITY;

        // SDL haptics range from 0-32767 but XInput uses 0-65535, so divide by 2 to correct for SDL's scaling
        effect.leftright.large_magnitude = lowFreqMotor / 2;
        effect.leftright.small_magnitude = highFreqMotor / 2;

        // Play the new effect
        m_GamepadState[controllerNumber].hapticEffectId = SDL_HapticNewEffect(haptic, &effect);
        if (m_GamepadState[controllerNumber].hapticEffectId >= 0) {
            SDL_HapticRunEffect(haptic, m_GamepadState[controllerNumber].hapticEffectId, 1);
        }
    } else if (m_GamepadState[controllerNumber].hapticMethod == GAMEPAD_HAPTIC_METHOD_SIMPLERUMBLE) {
        SDL_HapticRumblePlay(haptic,
                             std::min(1.0, (GAMEPAD_HAPTIC_SIMPLE_HIFREQ_MOTOR_WEIGHT*highFreqMotor +
                                            GAMEPAD_HAPTIC_SIMPLE_LOWFREQ_MOTOR_WEIGHT*lowFreqMotor) / 65535.0),
                             SDL_HAPTIC_INFINITY);
    }
#endif
}

void SdlInputHandler::rumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger)
{
    // Make sure the controller number is within our supported count
    if (controllerNumber >= MAX_GAMEPADS) {
        return;
    }

#if SDL_VERSION_ATLEAST(2, 0, 14)
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        GamepadState* state = &m_GamepadState[i];
        if (state->controller == nullptr || state->index != (short)controllerNumber) {
            continue;
        }
        const int rc = SDL_GameControllerRumbleTriggers(state->controller, leftTrigger, rightTrigger, 30000);
        if (rc != 0) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Trigger rumble player %d slot %d rc %d: %s",
                        controllerNumber, i, rc, SDL_GetError());
        }
    }
#endif
}

void SdlInputHandler::setMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz)
{
    // Make sure the controller number is within our supported count
    if (controllerNumber >= MAX_GAMEPADS) {
        return;
    }

#if HAVE_STEAM_CONTROLLER_DRIVER
    // A Steam Controller (2026) slot decimates its 250 Hz IMU to this rate itself.
    SteamControllerHost::setMotionEventState(controllerNumber, motionType, reportRateHz);
#endif

#if HAVE_STEAM_DECK_MOTION
    // Remembered per controller number; it applies when the Deck's pad is this player.
    if (m_SteamDeckMotion != nullptr) {
        m_SteamDeckMotion->link().setRate(controllerNumber, motionType, reportRateHz);
    }
#endif

#if SDL_VERSION_ATLEAST(2, 0, 14)
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        GamepadState* state = &m_GamepadState[i];
        if (state->controller == nullptr || state->index != (short)controllerNumber) {
            continue;
        }

        // Keep 1 Hz representable and reserve zero for disabled sensors. Round
        // up so millisecond decimation never exceeds the requested frequency.
        uint16_t reportPeriodMs = reportRateHz ? (uint16_t)((1000u + reportRateHz - 1u) / reportRateHz) : 0;
        switch (motionType) {
        case LI_MOTION_TYPE_ACCEL:
            state->accelReportPeriodMs = reportPeriodMs;
            SDL_GameControllerSetSensorEnabled(state->controller, SDL_SENSOR_ACCEL, reportRateHz ? SDL_TRUE : SDL_FALSE);
            break;

        case LI_MOTION_TYPE_GYRO:
            state->gyroReportPeriodMs = reportPeriodMs;
            SDL_GameControllerSetSensorEnabled(state->controller, SDL_SENSOR_GYRO, reportRateHz ? SDL_TRUE : SDL_FALSE);
            break;
        }
    }
#endif
}

void SdlInputHandler::setControllerLED(uint16_t controllerNumber, uint8_t r, uint8_t g, uint8_t b)
{
    // Make sure the controller number is within our supported count
    if (controllerNumber >= MAX_GAMEPADS) {
        return;
    }

#if SDL_VERSION_ATLEAST(2, 0, 14)
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        GamepadState* state = &m_GamepadState[i];
        if (state->controller == nullptr || state->index != (short)controllerNumber) {
            continue;
        }
        SDL_GameControllerSetLED(state->controller, r, g, b);
    }
#endif
}

void SdlInputHandler::setAdaptiveTriggers(uint16_t controllerNumber, DualSenseOutputReport *report)
{
#if SDL_VERSION_ATLEAST(2, 0, 16)
    if (controllerNumber < MAX_GAMEPADS && report != nullptr) {
        bool sent = false;
        for (int i = 0; i < MAX_GAMEPADS; i++) {
            GamepadState* state = &m_GamepadState[i];
            if (state->controller == nullptr ||
                state->index != (short)controllerNumber ||
                SDL_GameControllerGetType(state->controller) != SDL_CONTROLLER_TYPE_PS5) {
                continue;
            }

            const int rc = SDL_GameControllerSendEffect(state->controller, report, sizeof(*report));
            sent = true;
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Adaptive triggers player %d slot %d flags 0x%x types %u/%u rc %d%s",
                        controllerNumber,
                        i,
                        report->validFlag0,
                        report->leftTriggerEffectType,
                        report->rightTriggerEffectType,
                        rc,
                        rc != 0 ? SDL_GetError() : "");
        }
        if (!sent) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Adaptive triggers for player %d had no PS5 gamepad",
                        controllerNumber);
        }
    }
#endif
    SDL_free(report);
}

QString SdlInputHandler::getUnmappedGamepads()
{
    QString ret;

    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) failed: %s",
                     SDL_GetError());
    }

    MappingManager mappingManager;
    mappingManager.applyMappings();

    int numJoysticks = SDL_NumJoysticks();
    for (int i = 0; i < numJoysticks; i++) {
        if (!SDL_IsGameController(i)) {
            char guidStr[33];
            SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i),
                                      guidStr, sizeof(guidStr));
            const char* name = SDL_JoystickNameForIndex(i);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Unmapped joystick: %s %s",
                        name ? name : "<UNKNOWN>",
                        guidStr);
            SDL_Joystick* joy = SDL_JoystickOpen(i);
            if (joy != nullptr) {
                int numButtons = SDL_JoystickNumButtons(joy);
                int numHats = SDL_JoystickNumHats(joy);
                int numAxes = SDL_JoystickNumAxes(joy);

                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Number of axes: %d | Number of buttons: %d | Number of hats: %d",
                            numAxes, numButtons, numHats);

                if ((numAxes >= 4 && numAxes <= 8) && numButtons >= 8 && numHats <= 1) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                "Joystick likely to be an unmapped game controller");
                    if (!ret.isEmpty()) {
                        ret += ", ";
                    }

                    ret += name;
                }

                SDL_JoystickClose(joy);
            }
            else {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Unable to open joystick for query: %s",
                            SDL_GetError());
            }
        }
    }

    SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);

    // Flush stale events so they aren't processed by the main session event loop
    SDL_FlushEvents(SDL_JOYDEVICEADDED, SDL_JOYDEVICEREMOVED);
    SDL_FlushEvents(SDL_CONTROLLERDEVICEADDED, SDL_CONTROLLERDEVICEREMAPPED);

    return ret;
}

int SdlInputHandler::getAttachedGamepadMask()
{
    int count;
    int mask;

    if (!m_MultiController) {
        // Player 1 is always present in non-MC mode
        return 0x1;
    }

    count = mask = 0;
    int numJoysticks = SDL_NumJoysticks();
    for (int i = 0; i < numJoysticks; i++) {
        if (SDL_IsGameController(i)) {
            char guidStr[33];
            SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i),
                                      guidStr, sizeof(guidStr));

            if (!m_IgnoreDeviceGuids.contains(guidStr, Qt::CaseInsensitive))
            {
                mask |= (1 << count++);
            }
        }
    }

    return mask;
}

int SdlInputHandler::getAttachedPlayStationGamepadMask()
{
    int count = 0;
    int mask = 0;
    int numJoysticks = SDL_NumJoysticks();
    for (int i = 0; i < numJoysticks; i++) {
        if (!SDL_IsGameController(i)) {
            continue;
        }

        char guidStr[33];
        SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(i),
                                  guidStr, sizeof(guidStr));
        if (m_IgnoreDeviceGuids.contains(guidStr, Qt::CaseInsensitive)) {
            continue;
        }

        bool isPlayStationController;
#if SDL_VERSION_ATLEAST(2, 0, 12)
        const auto type = SDL_GameControllerTypeForIndex(i);
        isPlayStationController = type == SDL_CONTROLLER_TYPE_PS3 ||
                                  type == SDL_CONTROLLER_TYPE_PS4;
#if SDL_VERSION_ATLEAST(2, 0, 14)
        isPlayStationController = isPlayStationController ||
                                  type == SDL_CONTROLLER_TYPE_PS5;
#endif
#else
        isPlayStationController = SDL_JoystickGetDeviceVendor(i) == 0x054c;
#endif
        if (isPlayStationController && (!m_MultiController || count < MAX_GAMEPADS)) {
            mask |= 1 << (m_MultiController ? count : 0);
        }
        count++;
    }

    return mask;
}

void SdlInputHandler::updateSteamGamepadMask()
{
#if HAVE_STEAM_CONTROLLER_DRIVER
    SteamControllerHost::setActiveGamepadMask((uint16_t)m_GamepadMask);
#endif
#if HAVE_STEAM_DECK_MOTION
    // A grip pressed on its own re-sends the Deck pad's state with the current mask.
    if (m_SteamDeckMotion != nullptr) {
        m_SteamDeckMotion->link().setGamepadMask((int16_t)m_GamepadMask);
    }
#endif
}

void SdlInputHandler::handleSteamControllerEvent(SDL_UserEvent* event)
{
#if HAVE_STEAM_CONTROLLER_DRIVER
    int linkId, generation, kind;
    SteamControllerHost::unpackEvent(event->data1, event->data2, linkId, generation, kind);
    if (m_SteamController == nullptr) {
        return;
    }
    if (kind == SteamControllerHost::LinkConnected) {
        std::shared_ptr<SteamControllerLink> link = m_SteamController->manager().find(linkId);
        if (link) {
            steamControllerConnected(link, generation);
        }
    }
    else if (kind == SteamControllerHost::LinkDisconnected) {
        steamControllerDisconnected(linkId, generation);
    }
#else
    Q_UNUSED(event);
#endif
}

#if HAVE_STEAM_CONTROLLER_DRIVER

// Main thread: a Steam Controller (2026) link reported a controller. It shares the 16 slots and
// the gamepad mask with the SDL controllers: next free slot in multi-controller mode, player 0 in
// single-controller mode (its input is not merged with other pads, as in the Android client).
void SdlInputHandler::steamControllerConnected(const std::shared_ptr<SteamControllerLink>& link, int generation)
{
    if (!link->connected() || link->generation() != generation) {
        // Already gone again (or reconnected as a newer generation, whose own event follows)
        return;
    }

    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_SteamLinks[i] == link) {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "Steam Controller %s: duplicate arrival for generation %d ignored",
                        link->name().c_str(), generation);
            return;
        }
    }

    int i = 0;
    for (; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].controller == NULL && !m_GamepadState[i].steamOwned) {
            break;
        }
    }
    if (i == MAX_GAMEPADS) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "No open gamepad slots found for Steam Controller %s!", link->name().c_str());
        return;
    }

    GamepadState* state = &m_GamepadState[i];
    SDL_memset(state, 0, sizeof(*state));
    state->steamOwned = true;
    state->index = m_MultiController ? i : 0;
    m_SteamLinks[i] = link;
    m_SteamLinkGeneration[i] = generation;

    if (m_MultiController) {
        m_GamepadMask |= (1 << state->index);
    }
    else {
        SDL_assert(m_GamepadMask == 0x1);
    }
    updateSteamGamepadMask();

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Gamepad %d (player %d) is: Steam Controller (2026) via %s, %s (VID/PID: 0x%.4x/0x%.4x) (caps 0x%x)",
                i, state->index, link->transportName(), link->name().c_str(),
                SteamController::VENDOR_VALVE, link->productId(), link->capabilities());

    // Arrival with the mask including the new bit, then the cached attributes and battery.
    m_SteamHost->announce((uint8_t)state->index, link, generation);
}

void SdlInputHandler::steamControllerDisconnected(int linkId, int generation)
{
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (!m_SteamLinks[i] || m_SteamLinks[i]->id() != linkId || m_SteamLinkGeneration[i] != generation) {
            continue;
        }

        GamepadState* state = &m_GamepadState[i];
        std::shared_ptr<SteamControllerLink> link = m_SteamLinks[i];

        if (m_MultiController) {
            SDL_assert(m_GamepadMask & (1 << state->index));
            m_GamepadMask &= ~(1 << state->index);
        }
        else {
            SDL_assert(m_GamepadMask == 0x1);
        }

        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Gamepad %d is gone (Steam Controller %s)",
                    state->index, link->name().c_str());

        // Final zeroed event under the new mask, and no more forwarding for this link generation
        m_SteamHost->retire(link, (uint8_t)state->index, (uint16_t)m_GamepadMask);

        m_SteamLinks[i].reset();
        m_SteamLinkGeneration[i] = 0;
        SDL_memset(state, 0, sizeof(*state));
        return;
    }
}

#endif
