#pragma once

#include <QObject>
#include <QRect>
#include <QQmlEngine>
#include <QVariantList>
#include <QVariantMap>
#include "vrrtimingoptions.h"

class StreamingPreferences : public QObject
{
    Q_OBJECT

public:
    enum FpsPreset { LegacyFpsPreset, ExplicitFpsPreset, MaximumFpsPreset };
    Q_ENUM(FpsPreset)

    struct StreamVideoSettings {
        QSize resolution;
        int fps;
        int bitrateKbps;
        bool hdr;
        bool bitrateOverridden;
        bool fpsOverridden;
    };

    static StreamingPreferences* get(QQmlEngine *qmlEngine = nullptr);

    Q_INVOKABLE static int
    getDefaultBitrate(int width, int height, int fps, bool yuv444);

    // PyroWave needs roughly an order of magnitude more bandwidth than the
    // other codecs; see docs/pyrowave-protocol.md.
    Q_INVOKABLE static int
    getDefaultPyroWaveBitrate(int width, int height, int fps, bool yuv444, bool hdr);

    Q_INVOKABLE void save();

    void reload();
    Q_INVOKABLE void applyVrrPreset(int mode);
    int vrrBufferPerMille() const { return m_VrrTimingOptions.bufferPerMille; }
    int vrrTargetHundredths() const { return m_VrrTimingOptions.targetHundredths; }
    int vrrHistorySeconds() const { return m_VrrTimingOptions.historySeconds; }
    void setVrrBufferPerMille(int value);
    void setVrrTargetHundredths(int value);
    void setVrrHistorySeconds(int value);
    int vrrToleranceUs() const { return m_VrrTimingOptions.toleranceUs; }
    void setVrrToleranceUs(int value);
    VrrTimingOptions vrrTimingOptions() const { return m_VrrTimingOptions; }

    enum AudioConfig
    {
        AC_STEREO,
        AC_51_SURROUND,
        AC_71_SURROUND
    };
    Q_ENUM(AudioConfig)

    enum VideoCodecConfig
    {
        VCC_AUTO,
        VCC_FORCE_H264,
        VCC_FORCE_HEVC,
        VCC_FORCE_HEVC_HDR_DEPRECATED, // Kept for backwards compatibility
        VCC_FORCE_AV1,
        VCC_FORCE_PYROWAVE
    };
    Q_ENUM(VideoCodecConfig)

    enum VideoDecoderSelection
    {
        VDS_AUTO,
        VDS_FORCE_HARDWARE,
        VDS_FORCE_SOFTWARE
    };
    Q_ENUM(VideoDecoderSelection)

    // Persisted IDs also identify the VRR controller's timing profile. Keep
    // the numeric values stable when changing the user-facing names.
    enum VrrLatencyMode
    {
        VLM_SMOOTH = 0,
        VLM_BALANCED_TARGET = 1,
        VLM_LOW_LATENCY = 2,

        // Source compatibility for code using the former profile names.
        VLM_SMOOTHEST = VLM_SMOOTH,
        VLM_BALANCED = VLM_BALANCED_TARGET,
        VLM_LOWEST_LATENCY = VLM_LOW_LATENCY
    };
    Q_ENUM(VrrLatencyMode)

    // Mac only (for now)
    enum RendererSelection
    {
        RS_PROBE_ONLY = -1, // Only valid for probing decoder properties
        RS_AUTO,
        RS_VULKAN,
        RS_METAL,
        RS_AVSBDL
    };
    Q_ENUM(RendererSelection)

    enum WindowMode
    {
        WM_FULLSCREEN,
        WM_FULLSCREEN_DESKTOP,
        WM_WINDOWED
    };
    Q_ENUM(WindowMode)

    enum UIDisplayMode
    {
        UI_WINDOWED,
        UI_MAXIMIZED,
        UI_FULLSCREEN
    };
    Q_ENUM(UIDisplayMode)

    // New entries must go at the end of the enum
    // to avoid renumbering existing entries (which
    // would affect existing user preferences).
    enum Language
    {
        LANG_AUTO,
        LANG_EN,
        LANG_FR,
        LANG_ZH_CN,
        LANG_DE,
        LANG_NB_NO,
        LANG_RU,
        LANG_ES,
        LANG_JA,
        LANG_VI,
        LANG_TH,
        LANG_KO,
        LANG_HU,
        LANG_NL,
        LANG_SV,
        LANG_TR,
        LANG_UK,
        LANG_ZH_TW,
        LANG_PT,
        LANG_PT_BR,
        LANG_EL,
        LANG_IT,
        LANG_HI,
        LANG_PL,
        LANG_CS,
        LANG_HE,
        LANG_CKB,
        LANG_LT,
        LANG_ET,
        LANG_BG,
        LANG_EO,
        LANG_TA,
    };
    Q_ENUM(Language);

    enum CaptureSysKeysMode
    {
        CSK_OFF,
        CSK_FULLSCREEN,
        CSK_ALWAYS,
    };
    Q_ENUM(CaptureSysKeysMode);

    // What the Steam Controller (2026)'s four grip buttons become on the host
    enum SteamControllerGrips
    {
        SCG_PADDLES,   // Xbox Elite paddles 1-4 (R4, L4, R5, L5)
        SCG_DS4,       // DualShock extras: L4 Share, R4 touchpad click, L5 L3, R5 R3
        SCG_OFF,
    };
    Q_ENUM(SteamControllerGrips);

    Q_PROPERTY(int width MEMBER width NOTIFY displayModeChanged)
    Q_PROPERTY(int height MEMBER height NOTIFY displayModeChanged)
    Q_PROPERTY(int fps MEMBER fps NOTIFY displayModeChanged)
    Q_PROPERTY(FpsPreset fpsPreset MEMBER fpsPreset NOTIFY displayModeChanged)
    Q_PROPERTY(bool customFps MEMBER customFps NOTIFY displayModeChanged)
    Q_PROPERTY(int bitrateKbps MEMBER bitrateKbps NOTIFY bitrateChanged)
    // Calibrated PyroWave frame pace (0 = let the host choose); see PyroWaveLink::searchPace.
    Q_PROPERTY(int pyroWavePaceMbps MEMBER pyroWavePaceMbps NOTIFY bitrateChanged)
    Q_PROPERTY(bool autoAdjustBitrate MEMBER autoAdjustBitrate NOTIFY autoAdjustBitrateChanged)
    Q_PROPERTY(bool enableVsync MEMBER enableVsync NOTIFY enableVsyncChanged)
    Q_PROPERTY(bool enableVrr MEMBER enableVrr NOTIFY enableVrrChanged)
    Q_PROPERTY(bool benqGr10VrrRestart READ benqGr10VrrRestart WRITE setBenqGr10VrrRestart NOTIFY benqGr10VrrRestartChanged)
    bool benqGr10VrrRestart() const;
    void setBenqGr10VrrRestart(bool enabled);
    Q_PROPERTY(bool ultraLowLatencyVrr MEMBER ultraLowLatencyVrr NOTIFY ultraLowLatencyVrrChanged)
    Q_PROPERTY(int vrrLatencyMode MEMBER vrrLatencyMode NOTIFY vrrLatencyModeChanged)
    Q_PROPERTY(int vrrBufferPerMille READ vrrBufferPerMille WRITE setVrrBufferPerMille NOTIFY vrrTimingChanged)
    Q_PROPERTY(int vrrTargetHundredths READ vrrTargetHundredths WRITE setVrrTargetHundredths NOTIFY vrrTimingChanged)
    Q_PROPERTY(int vrrHistorySeconds READ vrrHistorySeconds WRITE setVrrHistorySeconds NOTIFY vrrTimingChanged)
    Q_PROPERTY(int vrrToleranceUs READ vrrToleranceUs WRITE setVrrToleranceUs NOTIFY vrrTimingChanged)
    Q_PROPERTY(bool smoothVrrFrameTiming MEMBER smoothVrrFrameTiming NOTIFY smoothVrrFrameTimingChanged)
    Q_PROPERTY(bool fsrJudderRepair MEMBER fsrJudderRepair NOTIFY fsrJudderRepairChanged)
    Q_PROPERTY(bool highPerformanceGpuPower MEMBER highPerformanceGpuPower NOTIFY highPerformanceGpuPowerChanged)
    Q_PROPERTY(bool traceVrrFrames MEMBER traceVrrFrames NOTIFY traceVrrFramesChanged)
    Q_PROPERTY(bool exportingDiagnostics MEMBER m_ExportingDiagnostics NOTIFY diagnosticsChanged)
    Q_PROPERTY(QString diagnosticsStatus MEMBER m_DiagnosticsStatus NOTIFY diagnosticsChanged)
    Q_PROPERTY(bool gameOptimizations MEMBER gameOptimizations NOTIFY gameOptimizationsChanged)
    Q_PROPERTY(bool playAudioOnHost MEMBER playAudioOnHost NOTIFY playAudioOnHostChanged)
    Q_PROPERTY(bool multiController MEMBER multiController NOTIFY multiControllerChanged)
    Q_PROPERTY(bool enableMdns MEMBER enableMdns NOTIFY enableMdnsChanged)
    Q_PROPERTY(bool quitAppAfter MEMBER quitAppAfter NOTIFY quitAppAfterChanged)
    Q_PROPERTY(bool absoluteMouseMode MEMBER absoluteMouseMode NOTIFY absoluteMouseModeChanged)
    Q_PROPERTY(bool absoluteTouchMode MEMBER absoluteTouchMode NOTIFY absoluteTouchModeChanged)
    Q_PROPERTY(bool connectionWarnings MEMBER connectionWarnings NOTIFY connectionWarningsChanged)
    Q_PROPERTY(bool steamPerformanceOverlayWarning MEMBER steamPerformanceOverlayWarning NOTIFY steamPerformanceOverlayWarningChanged)
    Q_PROPERTY(bool hideVrrBufferWarnings MEMBER hideVrrBufferWarnings NOTIFY hideVrrBufferWarningsChanged)
    Q_PROPERTY(bool configurationWarnings MEMBER configurationWarnings NOTIFY configurationWarningsChanged)
    Q_PROPERTY(bool richPresence MEMBER richPresence NOTIFY richPresenceChanged)
    Q_PROPERTY(bool gamepadMouse MEMBER gamepadMouse NOTIFY gamepadMouseChanged)
    Q_PROPERTY(bool detectNetworkBlocking MEMBER detectNetworkBlocking NOTIFY detectNetworkBlockingChanged)
    Q_PROPERTY(bool showPerformanceOverlay MEMBER showPerformanceOverlay NOTIFY showPerformanceOverlayChanged)
    Q_PROPERTY(bool showFrametimeGraph MEMBER showFrametimeGraph NOTIFY showFrametimeGraphChanged)
    Q_PROPERTY(AudioConfig audioConfig MEMBER audioConfig NOTIFY audioConfigChanged)
    Q_PROPERTY(VideoCodecConfig videoCodecConfig MEMBER videoCodecConfig NOTIFY videoCodecConfigChanged)
    Q_PROPERTY(bool enableHdr MEMBER enableHdr NOTIFY enableHdrChanged)
    Q_PROPERTY(bool enableYUV444 MEMBER enableYUV444 NOTIFY enableYUV444Changed)
    Q_PROPERTY(VideoDecoderSelection videoDecoderSelection MEMBER videoDecoderSelection NOTIFY videoDecoderSelectionChanged)
    Q_PROPERTY(RendererSelection rendererSelection MEMBER rendererSelection NOTIFY rendererSelectionChanged)
    Q_PROPERTY(WindowMode windowMode MEMBER windowMode NOTIFY windowModeChanged)
    Q_PROPERTY(WindowMode recommendedFullScreenMode MEMBER recommendedFullScreenMode CONSTANT)
    Q_PROPERTY(QString uiLastHostUuid MEMBER uiLastHostUuid NOTIFY uiPreferencesChanged)
    Q_PROPERTY(bool uiReducedMotion MEMBER uiReducedMotion NOTIFY uiPreferencesChanged)
    Q_PROPERTY(bool uiControllerFullscreen MEMBER uiControllerFullscreen NOTIFY uiControllerFullscreenChanged)
    Q_INVOKABLE void rememberUiSelection(const QString& hostUuid, int appId);
    Q_INVOKABLE int selectedUiApp(const QString& hostUuid) const;
    Q_INVOKABLE QVariantList recentUiApps(const QString& hostUuid) const;
    Q_INVOKABLE void recordUiPlay(const QString& hostUuid, int appId);
    Q_INVOKABLE QVariantMap appVideoOverrides(const QString& hostUuid, int appId) const;
    Q_INVOKABLE void saveAppVideoOverrides(const QString& hostUuid, int appId, const QVariantMap& overrides);
    StreamVideoSettings videoSettingsForApp(const QString& hostUuid, int appId) const;
    Q_PROPERTY(UIDisplayMode uiDisplayMode MEMBER uiDisplayMode NOTIFY uiDisplayModeChanged)
    Q_PROPERTY(bool swapMouseButtons MEMBER swapMouseButtons NOTIFY mouseButtonsChanged)
    Q_PROPERTY(bool muteOnFocusLoss MEMBER muteOnFocusLoss NOTIFY muteOnFocusLossChanged)
    Q_PROPERTY(bool backgroundGamepad MEMBER backgroundGamepad NOTIFY backgroundGamepadChanged)
    Q_PROPERTY(bool reverseScrollDirection MEMBER reverseScrollDirection NOTIFY reverseScrollDirectionChanged)
    Q_PROPERTY(bool swapFaceButtons MEMBER swapFaceButtons NOTIFY swapFaceButtonsChanged)
    Q_PROPERTY(bool keepAwake MEMBER keepAwake NOTIFY keepAwakeChanged)
    Q_PROPERTY(CaptureSysKeysMode captureSysKeysMode MEMBER captureSysKeysMode NOTIFY captureSysKeysModeChanged)
    Q_PROPERTY(bool steamControllerDriver MEMBER steamControllerDriver NOTIFY steamControllerChanged)
    Q_PROPERTY(bool steamControllerMotion MEMBER steamControllerMotion NOTIFY steamControllerChanged)
    Q_PROPERTY(bool steamDeckKeepImuOn MEMBER steamDeckKeepImuOn NOTIFY steamDeckMotionChanged)
    Q_PROPERTY(bool steamDeckMotion MEMBER steamDeckMotion NOTIFY steamDeckMotionChanged)
    Q_PROPERTY(bool steamDeckExtras MEMBER steamDeckExtras NOTIFY steamDeckExtrasChanged)
    Q_PROPERTY(bool steamDeckHaptics MEMBER steamDeckHaptics NOTIFY steamDeckExtrasChanged)
    Q_PROPERTY(bool steamControllerSplitPads MEMBER steamControllerSplitPads NOTIFY steamControllerChanged)
    Q_PROPERTY(SteamControllerGrips steamControllerGrips MEMBER steamControllerGrips NOTIFY steamControllerChanged)
    Q_PROPERTY(int steamControllerRumbleHold MEMBER steamControllerRumbleHold NOTIFY steamControllerChanged)
    Q_PROPERTY(bool steamControllerStickStretch MEMBER steamControllerStickStretch NOTIFY steamControllerChanged)
    Q_PROPERTY(int steamControllerHapticBoost MEMBER steamControllerHapticBoost NOTIFY steamControllerChanged)
    Q_PROPERTY(int steamControllerHapticPulseScale MEMBER steamControllerHapticPulseScale NOTIFY steamControllerChanged)
    Q_PROPERTY(int steamControllerHapticMasterGain MEMBER steamControllerHapticMasterGain NOTIFY steamControllerChanged)
    Q_PROPERTY(Language language MEMBER language NOTIFY languageChanged);

    Q_INVOKABLE bool retranslate();
    Q_INVOKABLE void openDiagnosticsFolder();
    Q_INVOKABLE void exportLatestDiagnostics();
    void setDiagnosticsStatus(const QString& message);

    // Return the available presets and any saved custom rate.
    Q_INVOKABLE QVariantList getFpsChoices(const QVariantList& refreshRates, bool belowRefresh = false) const;
    Q_INVOKABLE bool isMaximumFpsPreset(int selectedFps, int refreshHz) const;
    int resolvePresetFps(int selectedFps, int refreshHz) const;
    Q_INVOKABLE int fpsAfterVrrToggle(int refreshHz, bool enabled) const;

    // Directly accessible members for preferences
    int width;
    int height;
    int fps;
    bool customFps;
    FpsPreset fpsPreset;
    bool savedBelowRefresh;
    int bitrateKbps;
    bool autoAdjustBitrate;
    bool enableVsync;
    bool enableVrr;
    bool ultraLowLatencyVrr;
    int vrrLatencyMode;
    // Re-present the last frame inside a host gap longer than the panel's
    // adaptive-refresh floor, so the panel never engages its own
    // low-framerate compensation.
    bool smoothVrrFrameTiming;
    bool fsrJudderRepair = false;
    // Holds a standing presentation reserve so Reduce judder can even out
    // late host frames; applies only while smoothVrrFrameTiming is set.
    bool highPerformanceGpuPower;
    bool traceVrrFrames;
    bool gameOptimizations;
    bool playAudioOnHost;
    bool multiController;
    bool enableMdns;
    bool quitAppAfter;
    bool absoluteMouseMode;
    bool absoluteTouchMode;
    bool connectionWarnings;
    bool steamPerformanceOverlayWarning;
    bool hideVrrBufferWarnings;
    bool configurationWarnings;
    bool richPresence;
    bool gamepadMouse;
    bool detectNetworkBlocking;
    bool showPerformanceOverlay;
    bool showFrametimeGraph;
    bool swapMouseButtons;
    bool muteOnFocusLoss;
    bool backgroundGamepad;
    bool reverseScrollDirection;
    bool swapFaceButtons;
    bool keepAwake;
    int packetSize;
    int pyroWavePaceMbps;
    AudioConfig audioConfig;
    VideoCodecConfig videoCodecConfig;
    bool enableHdr;
    bool enableYUV444;
    VideoDecoderSelection videoDecoderSelection;
    WindowMode windowMode;
    WindowMode recommendedFullScreenMode;
    UIDisplayMode uiDisplayMode;
    QString uiLastHostUuid;
    bool uiReducedMotion = false;
    bool uiControllerFullscreen = true;
    Language language;
    CaptureSysKeysMode captureSysKeysMode;
    RendererSelection rendererSelection;
    // Steam Controller (2026) over USB cable / wireless puck (app/streaming/input/steamcontroller)
    bool steamControllerDriver;
    bool steamControllerMotion;
    // Steam Deck built-in gyro/accelerometer on Steam's virtual pad (app/streaming/input/steamdeck)
    bool steamDeckMotion;
    // Switch the Deck's IMU back on whenever Steam turns it off (fallback for the layout's gyro binding)
    bool steamDeckKeepImuOn;
    // Steam Deck back grips, trackpads and stick touch on Steam's virtual pad (same module)
    bool steamDeckExtras;
    // Steam's haptic reports from the host played on the Deck's trackpad actuators (needs the extras)
    bool steamDeckHaptics;
    bool steamControllerSplitPads;
    SteamControllerGrips steamControllerGrips;
    int steamControllerRumbleHold;   // ms a host rumble is held without a refresh; 0 = unlimited
    bool steamControllerStickStretch;
    // Bluetooth LE links only (the Android BLE driver's haptic knobs); the USB/puck path ignores them
    int steamControllerHapticBoost;       // dB added to Steam's 0x82 tick/click gain byte (0, 6, 12, 20)
    int steamControllerHapticPulseScale;  // percent of the 0x81 pulse on-time (100, 150, 200, 300)
    int steamControllerHapticMasterGain;  // dB written as setting 76 in the link settings (0 = not written, 6, 12)

private:
    VrrTimingOptions m_VrrTimingOptions = VrrTimingOptions::preset(1);

signals:
    void displayModeChanged();
    void bitrateChanged();
    void autoAdjustBitrateChanged();
    void enableVsyncChanged();
    void enableVrrChanged();
    void ultraLowLatencyVrrChanged();
    void vrrLatencyModeChanged();
    void vrrTimingChanged();
    void smoothVrrFrameTimingChanged();
    void fsrJudderRepairChanged();
    void highPerformanceGpuPowerChanged();
    void traceVrrFramesChanged();
    void diagnosticsChanged();
    void gameOptimizationsChanged();
    void playAudioOnHostChanged();
    void multiControllerChanged();
    void unsupportedFpsChanged();
    void enableMdnsChanged();
    void quitAppAfterChanged();
    void absoluteMouseModeChanged();
    void absoluteTouchModeChanged();
    void audioConfigChanged();
    void videoCodecConfigChanged();
    void enableHdrChanged();
    void enableYUV444Changed();
    void videoDecoderSelectionChanged();
    void uiDisplayModeChanged();
    void uiPreferencesChanged();
    void uiControllerFullscreenChanged();
    void recentUiAppsChanged(QString hostUuid);
    void appVideoOverridesChanged(const QString& hostUuid, int appId);
    void windowModeChanged();
    void connectionWarningsChanged();
    void steamPerformanceOverlayWarningChanged();
    void hideVrrBufferWarningsChanged();
    void configurationWarningsChanged();
    void richPresenceChanged();
    void gamepadMouseChanged();
    void detectNetworkBlockingChanged();
    void showPerformanceOverlayChanged();
    void showFrametimeGraphChanged();
    void mouseButtonsChanged();
    void muteOnFocusLossChanged();
    void backgroundGamepadChanged();
    void reverseScrollDirectionChanged();
    void swapFaceButtonsChanged();
    void captureSysKeysModeChanged();
    void steamControllerChanged();
    void steamDeckMotionChanged();
    void steamDeckExtrasChanged();
    void keepAwakeChanged();
    void languageChanged();
    void rendererSelectionChanged();
    void benqGr10VrrRestartChanged();

private:
    explicit StreamingPreferences(QQmlEngine *qmlEngine);

    QString getSuffixFromLanguage(Language lang);

    QQmlEngine* m_QmlEngine;
    bool m_ExportingDiagnostics = false;
    QString m_DiagnosticsStatus;
};
