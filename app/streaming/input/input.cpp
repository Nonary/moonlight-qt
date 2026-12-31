#include <Limelight.h>
#include "SDL_compat.h"
#include "streaming/session.h"
#include "settings/mappingmanager.h"
#include "streaming/input/dualsensehaptics.h"
#include "streaming/input/steamcontroller/steamcontrollerhost.h"
#include "streaming/input/steamcontroller/steamcontrollerprotocol.h"
#include "path.h"
#include "utils.h"

#include <QtGlobal>
#include <QDir>
#include <QGuiApplication>

#include <SDL_syswm.h>

#ifdef Q_OS_WIN32
#include <shobjidl.h>
#include <propsys.h>
#include <shellapi.h>
#endif

SdlInputHandler::SdlInputHandler(StreamingPreferences& prefs, int streamWidth, int streamHeight)
    : m_MultiController(prefs.multiController),
      m_GamepadMouse(prefs.gamepadMouse),
      m_SwapMouseButtons(prefs.swapMouseButtons),
      m_ReverseScrollDirection(prefs.reverseScrollDirection),
      m_SwapFaceButtons(prefs.swapFaceButtons),
      m_MouseWasInVideoRegion(false),
      m_PendingMouseButtonsAllUpOnVideoRegionLeave(false),
      m_PointerRegionLockActive(false),
      m_PointerRegionLockToggledByUser(false),
      m_FakeMouseCaptureActive(false),
      m_KeyboardCaptureActive(false),
      m_CaptureSystemKeysMode(prefs.captureSysKeysMode),
      m_MouseCursorCapturedVisibilityState(SDL_DISABLE),
      m_LongPressTimer(0),
      m_StreamWidth(streamWidth),
      m_StreamHeight(streamHeight),
      m_AbsoluteMouseMode(prefs.absoluteMouseMode),
      m_AbsoluteTouchMode(prefs.absoluteTouchMode),
      m_DisabledTouchFeedback(false),
      m_LeftButtonReleaseTimer(0),
      m_RightButtonReleaseTimer(0),
      m_DragTimer(0),
      m_DragButton(0),
      m_NumFingersDown(0)
{
    DualSenseHaptics::resetSpeakerGenerationFloor();

    // System keys are always captured when running without a DE
    if (!WMUtils::isRunningDesktopEnvironment()) {
        m_CaptureSystemKeysMode = StreamingPreferences::CSK_ALWAYS;
    }

    // Allow gamepad input when the app doesn't have focus if requested
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, prefs.backgroundGamepad ? "1" : "0");
    // The Steam Controller (2026) links bypass SDL and follow the same preference through
    // notifyFocusLost()/notifyFocusGained().
    m_BackgroundGamepad = prefs.backgroundGamepad;

#if !SDL_VERSION_ATLEAST(2, 0, 15)
    // For older versions of SDL (2.0.14 and earlier), use SDL_HINT_GRAB_KEYBOARD
    SDL_SetHintWithPriority(SDL_HINT_GRAB_KEYBOARD,
                            m_CaptureSystemKeysMode != StreamingPreferences::CSK_OFF ? "1" : "0",
                            SDL_HINT_OVERRIDE);
#endif

    // Opt-out of SDL's built-in Alt+Tab handling while keyboard grab is enabled
    SDL_SetHint(SDL_HINT_ALLOW_ALT_TAB_WHILE_GRABBED, "0");

    // Allow clicks to pass through to us when focusing the window. If we're in
    // absolute mouse mode, this will avoid the user having to click twice to
    // trigger a click on the host if the Moonlight window is not focused. In
    // relative mode, the click event will trigger the mouse to be recaptured.
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");

    // Enabling extended input reports allows rumble to function on Bluetooth PS4/PS5
    // controllers, but breaks DirectInput applications. We will enable it because
    // it's likely that working rumble is what the user is expecting. If they don't
    // want this behavior, they can override it with the environment variable.
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4_RUMBLE, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS5_RUMBLE, "1");
#ifdef SDL_HINT_JOYSTICK_ENHANCED_REPORTS
    SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1");
#endif

    // Populate special key combo configuration
    m_SpecialKeyCombos[KeyComboQuit].keyCombo = KeyComboQuit;
    m_SpecialKeyCombos[KeyComboQuit].keyCode = SDLK_q;
    m_SpecialKeyCombos[KeyComboQuit].scanCode = SDL_SCANCODE_Q;
    m_SpecialKeyCombos[KeyComboQuit].enabled = true;

    m_SpecialKeyCombos[KeyComboUngrabInput].keyCombo = KeyComboUngrabInput;
    m_SpecialKeyCombos[KeyComboUngrabInput].keyCode = SDLK_z;
    m_SpecialKeyCombos[KeyComboUngrabInput].scanCode = SDL_SCANCODE_Z;
    m_SpecialKeyCombos[KeyComboUngrabInput].enabled = WMUtils::isRunningDesktopEnvironment();

    m_SpecialKeyCombos[KeyComboToggleFullScreen].keyCombo = KeyComboToggleFullScreen;
    m_SpecialKeyCombos[KeyComboToggleFullScreen].keyCode = SDLK_x;
    m_SpecialKeyCombos[KeyComboToggleFullScreen].scanCode = SDL_SCANCODE_X;
    m_SpecialKeyCombos[KeyComboToggleFullScreen].enabled = WMUtils::isRunningDesktopEnvironment();

    m_SpecialKeyCombos[KeyComboToggleStatsOverlay].keyCombo = KeyComboToggleStatsOverlay;
    m_SpecialKeyCombos[KeyComboToggleStatsOverlay].keyCode = SDLK_s;
    m_SpecialKeyCombos[KeyComboToggleStatsOverlay].scanCode = SDL_SCANCODE_S;
    m_SpecialKeyCombos[KeyComboToggleStatsOverlay].enabled = true;

    m_SpecialKeyCombos[KeyComboToggleMouseMode].keyCombo = KeyComboToggleMouseMode;
    m_SpecialKeyCombos[KeyComboToggleMouseMode].keyCode = SDLK_m;
    m_SpecialKeyCombos[KeyComboToggleMouseMode].scanCode = SDL_SCANCODE_M;
    m_SpecialKeyCombos[KeyComboToggleMouseMode].enabled = true;

    m_SpecialKeyCombos[KeyComboToggleCursorHide].keyCombo = KeyComboToggleCursorHide;
    m_SpecialKeyCombos[KeyComboToggleCursorHide].keyCode = SDLK_c;
    m_SpecialKeyCombos[KeyComboToggleCursorHide].scanCode = SDL_SCANCODE_C;
    m_SpecialKeyCombos[KeyComboToggleCursorHide].enabled = true;

    m_SpecialKeyCombos[KeyComboToggleMinimize].keyCombo = KeyComboToggleMinimize;
    m_SpecialKeyCombos[KeyComboToggleMinimize].keyCode = SDLK_d;
    m_SpecialKeyCombos[KeyComboToggleMinimize].scanCode = SDL_SCANCODE_D;
    m_SpecialKeyCombos[KeyComboToggleMinimize].enabled = WMUtils::isRunningDesktopEnvironment();

    m_SpecialKeyCombos[KeyComboPasteText].keyCombo = KeyComboPasteText;
    m_SpecialKeyCombos[KeyComboPasteText].keyCode = SDLK_v;
    m_SpecialKeyCombos[KeyComboPasteText].scanCode = SDL_SCANCODE_V;
    m_SpecialKeyCombos[KeyComboPasteText].enabled = true;

    m_SpecialKeyCombos[KeyComboTogglePointerRegionLock].keyCombo = KeyComboTogglePointerRegionLock;
    m_SpecialKeyCombos[KeyComboTogglePointerRegionLock].keyCode = SDLK_l;
    m_SpecialKeyCombos[KeyComboTogglePointerRegionLock].scanCode = SDL_SCANCODE_L;
    m_SpecialKeyCombos[KeyComboTogglePointerRegionLock].enabled = true;

    m_SpecialKeyCombos[KeyComboQuitAndExit].keyCombo = KeyComboQuitAndExit;
    m_SpecialKeyCombos[KeyComboQuitAndExit].keyCode = SDLK_e;
    m_SpecialKeyCombos[KeyComboQuitAndExit].scanCode = SDL_SCANCODE_E;
    m_SpecialKeyCombos[KeyComboQuitAndExit].enabled = true;

    m_SpecialKeyCombos[KeyComboToggleKeyboardGrab].keyCombo = KeyComboToggleKeyboardGrab;
    m_SpecialKeyCombos[KeyComboToggleKeyboardGrab].keyCode = SDLK_k;
    m_SpecialKeyCombos[KeyComboToggleKeyboardGrab].scanCode = SDL_SCANCODE_K;
    m_SpecialKeyCombos[KeyComboToggleKeyboardGrab].enabled = WMUtils::isRunningDesktopEnvironment();

    m_SpecialKeyCombos[KeyComboToggleTimingGraph].keyCombo = KeyComboToggleTimingGraph;
    m_SpecialKeyCombos[KeyComboToggleTimingGraph].keyCode = SDLK_f;
    m_SpecialKeyCombos[KeyComboToggleTimingGraph].scanCode = SDL_SCANCODE_F;
    m_SpecialKeyCombos[KeyComboToggleTimingGraph].enabled = true;

    m_OldIgnoreDevices = SDL_GetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES);
    m_OldIgnoreDevicesExcept = SDL_GetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT);

    QString streamIgnoreDevices = qgetenv("STREAM_GAMECONTROLLER_IGNORE_DEVICES");
    QString streamIgnoreDevicesExcept = qgetenv("STREAM_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT");

    if (!streamIgnoreDevices.isEmpty() && !streamIgnoreDevices.endsWith(',')) {
        streamIgnoreDevices += ',';
    }
    streamIgnoreDevices += m_OldIgnoreDevices;

#if HAVE_STEAM_CONTROLLER_DRIVER
    // The Steam Controller (2026) driver below opens the controller's vendor HID collection
    // itself (cable: 28de:1302, Bluetooth LE: 28de:1303, wireless puck: 28de:1304). Keep SDL
    // away from it: the ignore list covers the evdev/DirectInput view and
    // SDL_HINT_JOYSTICK_HIDAPI_STEAM covers SDL 3.4's hidapi Triton driver, which claims all
    // three PIDs and would race us for the same reports and settings. (That hint also governs
    // the 2015 Steam Controller dongle's hidapi driver.)
    m_SteamHintChanged = false;
    m_OldHidapiSteamHint = SDL_GetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM);
    if (prefs.steamControllerDriver) {
        if (!streamIgnoreDevices.isEmpty() && !streamIgnoreDevices.endsWith(',')) {
            streamIgnoreDevices += ',';
        }
        streamIgnoreDevices += SteamController::SDL_IGNORE_DEVICES;
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM, "0");
        m_SteamHintChanged = true;
    }
#endif

    // STREAM_IGNORE_DEVICE_GUIDS allows to specify additional devices to be ignored when starting
    // the stream in case the scope of STREAM_GAMECONTROLLER_IGNORE_DEVICES is too broad. One such
    // case is "Steam Virtual Gamepad" where everything is under the same VID/PID, but different GUIDs.
    // Multiple GUIDs can be provided, but need to be separated by commas:
    //
    //     <GUID>,<GUID>,<GUID>,...
    //
    QString streamIgnoreDeviceGuids = qgetenv("STREAM_IGNORE_DEVICE_GUIDS");
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    m_IgnoreDeviceGuids = streamIgnoreDeviceGuids.split(',', Qt::SkipEmptyParts);
#else
    m_IgnoreDeviceGuids = streamIgnoreDeviceGuids.split(',', QString::SkipEmptyParts);
#endif

    // For SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES, we use the union of SDL_GAMECONTROLLER_IGNORE_DEVICES
    // and STREAM_GAMECONTROLLER_IGNORE_DEVICES while streaming. STREAM_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT
    // overrides SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT while streaming.
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES, streamIgnoreDevices.toUtf8());
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, streamIgnoreDevicesExcept.toUtf8());

    // We must initialize joystick explicitly before gamecontroller in order
    // to ensure we receive gamecontroller attach events for gamepads where
    // SDL doesn't have a built-in mapping. By starting joystick first, we
    // can allow mapping manager to update the mappings before GC attach
    // events are generated.
    SDL_assert(!SDL_WasInit(SDL_INIT_JOYSTICK));
    if (SDL_InitSubSystem(SDL_INIT_JOYSTICK) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_JOYSTICK) failed: %s",
                     SDL_GetError());
    }

    MappingManager mappingManager;
    mappingManager.applyMappings();

    // Flush gamepad arrival and departure events which may be queued before
    // starting the gamecontroller subsystem again. This prevents us from
    // receiving duplicate arrival and departure events for the same gamepad.
    SDL_FlushEvent(SDL_CONTROLLERDEVICEADDED);
    SDL_FlushEvent(SDL_CONTROLLERDEVICEREMOVED);

    // We need to reinit this each time, since you only get
    // an initial set of gamepad arrival events once per init.
    SDL_assert(!SDL_WasInit(SDL_INIT_GAMECONTROLLER));
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) failed: %s",
                     SDL_GetError());
    }

#if !SDL_VERSION_ATLEAST(2, 0, 9)
    SDL_assert(!SDL_WasInit(SDL_INIT_HAPTIC));
    if (SDL_InitSubSystem(SDL_INIT_HAPTIC) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_HAPTIC) failed: %s",
                     SDL_GetError());
    }
#endif

    // Initialize the gamepad mask with currently attached gamepads to avoid
    // causing gamepads to unexpectedly disappear and reappear on the host
    // during stream startup as we detect currently attached gamepads one at a time.
    m_GamepadMask = getAttachedGamepadMask();

    SDL_zero(m_GamepadState);
    SDL_zero(m_LastTouchDownEvent);
    SDL_zero(m_LastTouchUpEvent);
    SDL_zero(m_TouchDownEvent);

#if HAVE_STEAM_CONTROLLER_DRIVER
    m_SteamHost = nullptr;
    m_SteamController = nullptr;
    SDL_zero(m_SteamLinkGeneration);
    if (prefs.steamControllerDriver) {
        SteamControllerConfig config;
        config.motion = prefs.steamControllerMotion;
        config.splitPads = prefs.steamControllerSplitPads;
        config.grips = prefs.steamControllerGrips == StreamingPreferences::SCG_DS4 ? SteamControllerConfig::GripsDs4 :
                       prefs.steamControllerGrips == StreamingPreferences::SCG_OFF ? SteamControllerConfig::GripsOff :
                       SteamControllerConfig::GripsPaddles;
        config.stickStretch = prefs.steamControllerStickStretch;
        config.hapticBoostDb = prefs.steamControllerHapticBoost;
        config.hapticPulseScalePercent = prefs.steamControllerHapticPulseScale;
        config.hapticMasterGainDb = prefs.steamControllerHapticMasterGain;
#if defined(Q_OS_LINUX)
        // One hidraw node per Bluetooth LE controller (uhid): keep it when its probe is unanswered.
        config.keepUnansweredBleNodes = true;
#endif
        m_SteamHost = new SteamControllerHost();
        SteamControllerHost::setActiveGamepadMask(m_GamepadMask);
        m_SteamController = new SteamControllerRunner(config, prefs.steamControllerRumbleHold, m_SteamHost);
    }
#endif

#if HAVE_STEAM_DECK_MOTION
    static_assert(SteamDeckMotion::MOTION_ACCEL == LI_MOTION_TYPE_ACCEL &&
                  SteamDeckMotion::MOTION_GYRO == LI_MOTION_TYPE_GYRO &&
                  SteamDeckMotion::TOUCH_DOWN == LI_TOUCH_EVENT_DOWN &&
                  SteamDeckMotion::TOUCH_UP == LI_TOUCH_EVENT_UP &&
                  SteamDeckMotion::TOUCH_MOVE == LI_TOUCH_EVENT_MOVE,
                  "the Steam Deck module uses Moonlight's motion and touch event values");
    static_assert(SteamDeckMotion::PADDLE1 == PADDLE1_FLAG && SteamDeckMotion::PADDLE2 == PADDLE2_FLAG &&
                  SteamDeckMotion::PADDLE3 == PADDLE3_FLAG && SteamDeckMotion::PADDLE4 == PADDLE4_FLAG &&
                  SteamDeckMotion::TOUCHPAD_CLICK == TOUCHPAD_FLAG &&
                  SteamDeckMotion::LEFT_STICK_TOUCH == LEFT_STICK_TOUCH_FLAG &&
                  SteamDeckMotion::RIGHT_STICK_TOUCH == RIGHT_STICK_TOUCH_FLAG &&
                  SteamDeckMotion::LEFT_PAD_CLICK == LEFT_PAD_CLICK_FLAG &&
                  SteamDeckMotion::RIGHT_PAD_CLICK == RIGHT_PAD_CLICK_FLAG &&
                  SteamDeckMotion::LEFT_TRIGGER_CLICK == LEFT_TRIGGER_CLICK_FLAG &&
                  SteamDeckMotion::RIGHT_TRIGGER_CLICK == RIGHT_TRIGGER_CLICK_FLAG,
                  "the Steam Deck module uses Moonlight's button flags and the Steam Controller extension's");
    // Started before initializeControllers() so Steam's pad for the Deck can be matched as
    // it is announced. The reader thread calls the sinks; LiSend* is safe from any thread.
    m_SteamDeckMotion = nullptr;
    if (prefs.steamDeckMotion || prefs.steamDeckExtras) {
        SteamDeckMotionLink::Features features;
        features.motion = prefs.steamDeckMotion;
        features.extras = prefs.steamDeckExtras;
        // The haptics belong to the Steam Controller the extras make the host emulate.
        features.haptics = prefs.steamDeckExtras && prefs.steamDeckHaptics;
        SteamDeckMotionLink::Sinks sinks;
        sinks.motion = [](uint8_t controllerNumber, uint8_t motionType, float x, float y, float z) {
            LiSendControllerMotionEvent(controllerNumber, motionType, x, y, z);
        };
        sinks.state = [](int16_t controllerNumber, int16_t activeGamepadMask, int buttonFlags, uint8_t leftTrigger,
                         uint8_t rightTrigger, int16_t leftStickX, int16_t leftStickY, int16_t rightStickX,
                         int16_t rightStickY) {
            LiSendMultiControllerEvent(controllerNumber, activeGamepadMask, buttonFlags, leftTrigger, rightTrigger,
                                       leftStickX, leftStickY, rightStickX, rightStickY);
        };
        sinks.touch = [](uint8_t controllerNumber, uint8_t eventType, uint8_t touchpadIndex, uint32_t pointerId,
                         float x, float y, float pressure) {
            LiSendControllerTouchEvent2(controllerNumber, eventType, touchpadIndex, pointerId, x, y, pressure);
        };
        m_SteamDeckMotion = new SteamDeckMotionRunner(features, sinks);
        // Set before any pad is attached: the reader only switches the IMU on for an attached pad.
        m_SteamDeckMotion->link().setKeepImuOn(prefs.steamDeckKeepImuOn);
        if (prefs.steamDeckMotion && !prefs.steamDeckKeepImuOn) {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Steam Deck motion: not switching the IMU on; the Steam Input layout must keep the gyro on");
        }
    }
#endif
}

SdlInputHandler::~SdlInputHandler()
{
#if HAVE_STEAM_DECK_MOTION
    // Stop the reader thread while the connection is still up (this precedes LiStopConnection()).
    delete m_SteamDeckMotion;
    m_SteamDeckMotion = nullptr;
#endif

#if HAVE_STEAM_CONTROLLER_DRIVER
    // Nothing more goes to the host from the driver threads, then the stop sequence (motors
    // off, lizard mode back on) runs before the devices close. This precedes LiStopConnection().
    if (m_SteamHost != nullptr) {
        m_SteamHost->shutdown();
    }
    delete m_SteamController;
    m_SteamController = nullptr;
    delete m_SteamHost;
    m_SteamHost = nullptr;
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        m_SteamLinks[i].reset();
    }
#endif

    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (m_GamepadState[i].mouseEmulationTimer != 0) {
            Session::get()->notifyMouseEmulationMode(false);
            SDL_RemoveTimer(m_GamepadState[i].mouseEmulationTimer);
        }
#if !SDL_VERSION_ATLEAST(2, 0, 9)
        if (m_GamepadState[i].haptic != nullptr) {
            SDL_HapticClose(m_GamepadState[i].haptic);
        }
#endif
        if (m_GamepadState[i].controller != nullptr) {
            if (m_GamepadState[i].hapticsAttached) DualSenseHaptics::detach(m_GamepadState[i].index);
            SDL_GameControllerClose(m_GamepadState[i].controller);
        }
    }

    SDL_RemoveTimer(m_LongPressTimer);
    SDL_RemoveTimer(m_LeftButtonReleaseTimer);
    SDL_RemoveTimer(m_RightButtonReleaseTimer);
    SDL_RemoveTimer(m_DragTimer);

#if !SDL_VERSION_ATLEAST(2, 0, 9)
    SDL_QuitSubSystem(SDL_INIT_HAPTIC);
    SDL_assert(!SDL_WasInit(SDL_INIT_HAPTIC));
#endif

    SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
    SDL_assert(!SDL_WasInit(SDL_INIT_GAMECONTROLLER));

    SDL_QuitSubSystem(SDL_INIT_JOYSTICK);
    SDL_assert(!SDL_WasInit(SDL_INIT_JOYSTICK));

    // Return background event handling to off
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "0");

    // Restore the ignored devices
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES, m_OldIgnoreDevices.toUtf8());
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT, m_OldIgnoreDevicesExcept.toUtf8());
#if HAVE_STEAM_CONTROLLER_DRIVER
    if (m_SteamHintChanged) {
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM, m_OldHidapiSteamHint.toUtf8());
    }
#endif

#ifdef STEAM_LINK
    // Hide SDL's cursor on Steam Link after quitting the stream.
    // FIXME: We should also do this for other situations where SDL
    // and Qt will draw their own mouse cursors like KMSDRM or RPi
    // video backends.
    SDL_ShowCursor(SDL_DISABLE);
#endif
}

void SdlInputHandler::setWindow(SDL_Window *window)
{
    m_Window = window;

#ifdef Q_OS_WIN32
    // Keep Windows from consuming edge swipes (Action Center, Widgets, Task View)
    // while we're fullscreen, so those touches reach the host instead.
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (window != nullptr && SDL_GetWindowWMInfo(window, &info) && info.subsystem == SDL_SYSWM_WINDOWS) {
        // PKEY_EdgeGesture_DisableTouchWhenFullscreen
        static const PROPERTYKEY edgeGestureKey = {
            { 0x32CE38B2, 0x2C9A, 0x41B1, { 0x9B, 0xC5, 0xB3, 0x78, 0x43, 0x94, 0xAA, 0x44 } }, 2
        };

        IPropertyStore* propStore;
        if (SUCCEEDED(SHGetPropertyStoreForWindow(info.info.win.window, IID_PPV_ARGS(&propStore)))) {
            PROPVARIANT val;
            PropVariantInit(&val);
            val.vt = VT_BOOL;
            val.boolVal = VARIANT_TRUE;
            HRESULT hr = propStore->SetValue(edgeGestureKey, val);
            if (FAILED(hr)) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Failed to disable edge gestures: %x",
                            (unsigned int)hr);
            }
            propStore->Release();
        }
    }
#endif
}

void SdlInputHandler::raiseAllKeys()
{
    if (m_KeysDown.isEmpty()) {
        return;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Raising %d keys",
                (int)m_KeysDown.count());

    for (auto keyDown : std::as_const(m_KeysDown)) {
        LiSendKeyboardEvent(keyDown, KEY_ACTION_UP, 0);
    }

    m_KeysDown.clear();
}

void SdlInputHandler::notifyMouseLeave()
{
    // SDL on Windows doesn't send the mouse button up until the mouse re-enters the window
    // after leaving it. This breaks some of the Aero snap gestures, so we'll capture it to
    // allow us to receive the mouse button up events later.
    //
    // On macOS and X11, capturing the mouse allows us to receive mouse motion outside the
    // window (button up already worked without capture).
    if (m_AbsoluteMouseMode && isCaptureActive()) {
        // NB: Not using SDL_GetGlobalMouseState() because we want our state not the system's
        Uint32 mouseState = SDL_GetMouseState(nullptr, nullptr);
        for (Uint32 button = SDL_BUTTON_LEFT; button <= SDL_BUTTON_X2; button++) {
            if (mouseState & SDL_BUTTON(button)) {
                SDL_CaptureMouse(SDL_TRUE);
                break;
            }
        }
    }
}

void SdlInputHandler::notifyFocusLost()
{
    // Release mouse cursor when another window is activated (e.g. by using ALT+TAB).
    // This lets user to interact with our window's title bar and with the buttons in it.
    // Doing this while the window is full-screen breaks the transition out of FS
    // (desktop and exclusive), so we must check for that before releasing mouse capture.
    if (!(SDL_GetWindowFlags(m_Window) & SDL_WINDOW_FULLSCREEN) && !m_AbsoluteMouseMode) {
        setCaptureActive(false);
    }

    // Raise all keys that are currently pressed. If we don't do this, certain keys
    // used in shortcuts that cause focus loss (such as Alt+Tab) may get stuck down.
    raiseAllKeys();

#if HAVE_STEAM_CONTROLLER_DRIVER
    // Raw HID gamepad input follows the background gamepad preference like SDL's pads.
    if (m_SteamHost != nullptr) {
        SteamControllerHost::notifyWindowFocus(false, m_BackgroundGamepad);
    }
#endif

#if HAVE_STEAM_DECK_MOTION
    // The Deck's motion follows its SDL pad: with background input off, SDL stops the pad's
    // events while unfocused, so the gyro stops too (a moving gyro gets one zero sample).
    if (m_SteamDeckMotion != nullptr) {
        m_SteamDeckMotion->link().setSuppressed(!m_BackgroundGamepad);
    }
#endif
}

void SdlInputHandler::notifyFocusGained()
{
#if HAVE_STEAM_CONTROLLER_DRIVER
    if (m_SteamHost != nullptr) {
        SteamControllerHost::notifyWindowFocus(true, m_BackgroundGamepad);
    }
#endif
#if HAVE_STEAM_DECK_MOTION
    if (m_SteamDeckMotion != nullptr) {
        m_SteamDeckMotion->link().setSuppressed(false);
    }
#endif
}

bool SdlInputHandler::isCaptureActive()
{
    if (SDL_GetRelativeMouseMode()) {
        return true;
    }

    // Some platforms don't support SDL_SetRelativeMouseMode
    return m_FakeMouseCaptureActive;
}

void SdlInputHandler::updateKeyboardGrabState()
{
    bool shouldGrab = m_CaptureSystemKeysMode != StreamingPreferences::CSK_OFF && isCaptureActive();
    if (shouldGrab) {
        Uint32 windowFlags = SDL_GetWindowFlags(m_Window);
        if (m_CaptureSystemKeysMode == StreamingPreferences::CSK_FULLSCREEN &&
            !(windowFlags & SDL_WINDOW_FULLSCREEN)) {
            // Ungrab if it's fullscreen only and we left fullscreen
            shouldGrab = false;
        }
    }

    // Don't close the window on Alt+F4 when keyboard grab is enabled
    SDL_SetHint(SDL_HINT_WINDOWS_NO_CLOSE_ON_ALT_F4, shouldGrab ? "1" : "0");

#if SDL_VERSION_ATLEAST(2, 0, 15)
    // On SDL 2.0.15+, we can get keyboard-only grab on Win32, X11, and Wayland.
    // SDL 2.0.18 adds keyboard grab on macOS (if built with non-AppStore APIs).
    SDL_SetWindowKeyboardGrab(m_Window, shouldGrab ? SDL_TRUE : SDL_FALSE);
#endif

    m_KeyboardCaptureActive = shouldGrab;
}

bool SdlInputHandler::isSystemKeyCaptureActive()
{
    if (m_CaptureSystemKeysMode == StreamingPreferences::CSK_OFF) {
        return false;
    }

    if (m_Window == nullptr) {
        return false;
    }

    // NB: We used to check SDL_WINDOW_KEYBOARD_GRABBED here, but this isn't
    // always set when capture "fails" on SDL3, even though the user may have
    // configured the compositor to pass through system keys to us anyway.
    // See issues #1776 and #1900 for details.
    Uint32 windowFlags = SDL_GetWindowFlags(m_Window);
    if (!(windowFlags & SDL_WINDOW_INPUT_FOCUS) || !m_KeyboardCaptureActive) {
        return false;
    }

    if (m_CaptureSystemKeysMode == StreamingPreferences::CSK_FULLSCREEN &&
            !(windowFlags & SDL_WINDOW_FULLSCREEN)) {
        return false;
    }

    return true;
}

void SdlInputHandler::setCaptureActive(bool active)
{
    if (active) {
        // If we're in relative mode, try to activate SDL's relative mouse mode
        if (m_AbsoluteMouseMode || SDL_SetRelativeMouseMode(SDL_TRUE) < 0) {
            // Relative mouse mode didn't work or was disabled, so we'll just hide the cursor
            SDL_ShowCursor(m_MouseCursorCapturedVisibilityState);
            m_FakeMouseCaptureActive = true;
        }

        // Synchronize the client and host cursor when activating absolute capture
        if (m_AbsoluteMouseMode) {
            int mouseX, mouseY;
            int windowX, windowY;

            // We have to use SDL_GetGlobalMouseState() because macOS may not reflect
            // the new position of the mouse when outside the window.
            SDL_GetGlobalMouseState(&mouseX, &mouseY);

            // Convert global mouse state to window-relative
            SDL_GetWindowPosition(m_Window, &windowX, &windowY);
            mouseX -= windowX;
            mouseY -= windowY;

            if (isMouseInVideoRegion(mouseX, mouseY)) {
                // Synthesize a mouse event to synchronize the cursor
                SDL_MouseMotionEvent motionEvent = {};
                motionEvent.type = SDL_MOUSEMOTION;
                motionEvent.timestamp = SDL_GetTicks();
                motionEvent.windowID = SDL_GetWindowID(m_Window);
                motionEvent.x = mouseX;
                motionEvent.y = mouseY;
                handleMouseMotionEvent(&motionEvent);
            }
        }
    }
    else {
        if (m_FakeMouseCaptureActive) {
            // Display the cursor again
            SDL_ShowCursor(SDL_ENABLE);
            m_FakeMouseCaptureActive = false;
        }
        else {
            SDL_SetRelativeMouseMode(SDL_FALSE);
        }
    }

    // Update mouse pointer region constraints
    updatePointerRegionLock();

    // Now update the keyboard grab
    updateKeyboardGrabState();
}

void SdlInputHandler::handleTouchFingerEvent(SDL_TouchFingerEvent* event)
{
#if SDL_VERSION_ATLEAST(2, 0, 10)
    if (SDL_GetTouchDeviceType(event->touchId) != SDL_TOUCH_DEVICE_DIRECT) {
        // Ignore anything that isn't a touchscreen. We may get callbacks
        // for trackpads, but we want to handle those in the mouse path.
        return;
    }
#elif defined(Q_OS_DARWIN)
    // SDL2 sends touch events from trackpads by default on
    // macOS. This totally screws our actual mouse handling,
    // so we must explicitly ignore touch events on macOS
    // until SDL 2.0.10 where we have SDL_GetTouchDeviceType()
    // to tell them apart.
    return;
#endif

    if (m_AbsoluteTouchMode) {
        handleAbsoluteFingerEvent(event);
    }
    else {
        handleRelativeFingerEvent(event);
    }
}
