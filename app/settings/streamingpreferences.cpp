#include "streamingpreferences.h"
#include "streaming/video/pyrowave/pyrowavecalibrationpolicy.h"
#include "utils.h"
#include "streaming/vrrratepolicy.h"
#include "diagnostics/diagnosticcapture.h"

#include <QSettings>
#include <QTranslator>
#include <QCoreApplication>
#include <QLocale>
#include <QReadWriteLock>
#include <QVariantMap>
#include <QtMath>
#include <QDesktopServices>
#include <QDir>
#include <QThread>
#include <QUrl>

#include <QtDebug>

#include <vector>

#define SER_STREAMSETTINGS "streamsettings"
#define SER_WIDTH "width"
#define SER_HEIGHT "height"
#define SER_FPS "fps"
#define SER_BITRATE "bitrate"
#define SER_AUTOADJUSTBITRATE "autoadjustbitrate"
#define SER_FULLSCREEN "fullscreen"
#define SER_VSYNC "vsync"
#define SER_ENABLEVRR "enablevrr"
#define SER_BENQ_GR10_RESTART "benqgr10vrrrestart"
#define SER_VRRLATENCYFIX "vrrlatencyfix"
#define SER_VRRLATENCYMODE "vrrlatencymode"
#define SER_VRRTIMINGPRESETREVISION "vrrtimingpresetrevision"
#define SER_SMOOTHVRRFRAMETIMING "smoothvrrframetiming"
#define SER_FSRJUDDERREPAIR "fsrjudderrepair"
#define SER_HIGHPERFORMANCEGPUPOWER "highperformancegpupower"
#define SER_TRACEVRRFRAMES "tracevrrframes"
#define SER_GAMEOPTS "gameopts"
#define SER_HOSTAUDIO "hostaudio"
#define SER_MULTICONT "multicontroller"
#define SER_AUDIOCFG "audiocfg"
#define SER_VIDEOCFG "videocfg"
#define SER_HDR "hdr"
#define SER_YUV444 "yuv444"
#define SER_VIDEODEC "videodec"
#define SER_WINDOWMODE "windowmode"
#define SER_MDNS "mdns"
#define SER_QUITAPPAFTER "quitAppAfter"
#define SER_ABSMOUSEMODE "mouseacceleration"
#define SER_ABSTOUCHMODE "abstouchmode"
#define SER_STARTWINDOWED "startwindowed"
#define SER_FRAMEPACING "framepacing"
#define SER_CONNWARNINGS "connwarnings"
#define SER_STEAMOVERLAYWARNING "steamperformanceoverlaywarning"
#define SER_HIDEVRRBUFFERWARNINGS "hidevrrbufferwarnings"
#define SER_CONFWARNINGS "confwarnings"
#define SER_UIDISPLAYMODE "uidisplaymode"
#define SER_RICHPRESENCE "richpresence"
#define SER_GAMEPADMOUSE "gamepadmouse"
#define SER_DEFAULTVER "defaultver"
#define SER_PACKETSIZE "packetsize"
#define SER_PYROWAVEPACE "pyrowavepacembps"
#define SER_DETECTNETBLOCKING "detectnetblocking"
#define SER_SHOWPERFOVERLAY "showperfoverlay"
#define SER_SHOWFRAMETIMEGRAPH "showframetimegraph"
#define SER_SWAPMOUSEBUTTONS "swapmousebuttons"
#define SER_MUTEONFOCUSLOSS "muteonfocusloss"
#define SER_BACKGROUNDGAMEPAD "backgroundgamepad"
#define SER_REVERSESCROLL "reversescroll"
#define SER_SWAPFACEBUTTONS "swapfacebuttons"
#define SER_CAPTURESYSKEYS "capturesyskeys"
#define SER_STEAMCONTROLLERDRIVER "steamcontrollerdriver"
#define SER_STEAMCONTROLLERMOTION "steamcontrollermotion"
#define SER_STEAMDECKKEEPIMUON "steamdeckkeepimuon"
#define SER_STEAMDECKMOTION "steamdeckmotion"
#define SER_STEAMDECKEXTRAS "steamdeckextras"
#define SER_STEAMDECKHAPTICS "steamdeckhaptics"
#define SER_STEAMCONTROLLERSPLITPADS "steamcontrollersplitpads"
#define SER_STEAMCONTROLLERGRIPS "steamcontrollergrips"
#define SER_STEAMCONTROLLERRUMBLEHOLD "steamcontrollerrumblehold"
#define SER_STEAMCONTROLLERSTICKSTRETCH "steamcontrollerstickstretch"
#define SER_STEAMCONTROLLERHAPTICBOOST "steamcontrollerhapticboost"
#define SER_STEAMCONTROLLERHAPTICPULSESCALE "steamcontrollerhapticpulsescale"
#define SER_STEAMCONTROLLERHAPTICMASTERGAIN "steamcontrollerhapticmastergain"
#define SER_KEEPAWAKE "keepawake"
#define SER_LANGUAGE "language"
#define SER_RENDERER "renderer"

#define CURRENT_DEFAULT_VER 2
#define CURRENT_VRR_TIMING_PRESET_REVISION 5

static StreamingPreferences* s_GlobalPrefs;

Q_GLOBAL_STATIC(QReadWriteLock, s_GlobalPrefsLock)

StreamingPreferences::StreamingPreferences(QQmlEngine *qmlEngine)
    : m_QmlEngine(qmlEngine)
{
    reload();
}

StreamingPreferences* StreamingPreferences::get(QQmlEngine *qmlEngine)
{
    {
        QReadLocker readGuard(s_GlobalPrefsLock);

        // If we have a preference object and it's associated with a QML engine or
        // if the caller didn't specify a QML engine, return the existing object.
        if (s_GlobalPrefs && (s_GlobalPrefs->m_QmlEngine || !qmlEngine)) {
            // The lifetime logic here relies on the QML engine also being a singleton.
            Q_ASSERT(!qmlEngine || s_GlobalPrefs->m_QmlEngine == qmlEngine);
            return s_GlobalPrefs;
        }
    }

    {
        QWriteLocker writeGuard(s_GlobalPrefsLock);

        // If we already have an preference object but the QML engine is now available,
        // associate the QML engine with the preferences.
        if (s_GlobalPrefs) {
            if (!s_GlobalPrefs->m_QmlEngine) {
                s_GlobalPrefs->m_QmlEngine = qmlEngine;
            }
            else {
                // We could reach this codepath if another thread raced with us
                // and created the object while we were outside the pref lock.
                Q_ASSERT(!qmlEngine || s_GlobalPrefs->m_QmlEngine == qmlEngine);
            }
        }
        else {
            s_GlobalPrefs = new StreamingPreferences(qmlEngine);
        }

        return s_GlobalPrefs;
    }
}

void StreamingPreferences::reload()
{
    QSettings settings;

    int defaultVer = settings.value(SER_DEFAULTVER, 0).toInt();

#ifdef Q_OS_DARWIN
    recommendedFullScreenMode = WindowMode::WM_FULLSCREEN_DESKTOP;
#else
    // Wayland doesn't support modesetting, so use fullscreen desktop mode
    // unless we have a slow GPU (which can take advantage of wp_viewporter
    // to reduce GPU load with lower resolution video streams).
    if (WMUtils::isRunningWayland() && !WMUtils::isGpuSlow()) {
        recommendedFullScreenMode = WindowMode::WM_FULLSCREEN_DESKTOP;
    }
    else {
        recommendedFullScreenMode = WindowMode::WM_FULLSCREEN;
    }
#endif

    width = settings.value(SER_WIDTH, 1280).toInt();
    height = settings.value(SER_HEIGHT, 720).toInt();
    fps = settings.value(SER_FPS, 60).toInt();
    fpsPreset = static_cast<FpsPreset>(settings.value("fpspreset", LegacyFpsPreset).toInt());
    customFps = settings.value("customfps", false).toBool();
    enableYUV444 = settings.value(SER_YUV444, false).toBool();
    bitrateKbps = settings.value(SER_BITRATE, getDefaultBitrate(width, height, fps, enableYUV444)).toInt();
    autoAdjustBitrate = settings.value(SER_AUTOADJUSTBITRATE, true).toBool();
    enableVsync = settings.value(SER_VSYNC, true).toBool();
    enableVrr = settings.value(SER_ENABLEVRR, false).toBool();
    savedBelowRefresh = enableVrr;
    ultraLowLatencyVrr = settings.value("ultralowlatencyvrr", false).toBool();
    // DXGI queue admission is automatic when the fallback chain supports it.
    settings.remove(QStringLiteral("experimentaldxgiwaitable"));
    // VRR adaptive presentation always requires tearing permission. Remove
    // the retired override so stale profiles cannot disable native VRR.
    settings.remove(QStringLiteral("allowvrrtearing"));
    settings.remove(QStringLiteral("vrrallowtearing"));
    vrrLatencyMode = VLM_BALANCED;
    bool haveSavedVrrLatencyMode = false;
    if (settings.contains(SER_VRRLATENCYMODE)) {
        bool validMode = false;
        const int savedMode = settings.value(SER_VRRLATENCYMODE).toInt(&validMode);
        if (validMode && savedMode >= VLM_SMOOTH && savedMode <= VLM_LOW_LATENCY) {
            vrrLatencyMode = savedMode;
            haveSavedVrrLatencyMode = true;
        }
    }
    else if (settings.contains(SER_VRRLATENCYFIX)) {
        // Preserve the old checkbox choice while new users start on Balanced Target.
        vrrLatencyMode = settings.value(SER_VRRLATENCYFIX).toBool() ? VLM_BALANCED_TARGET : VLM_SMOOTH;
    }
    const VrrTimingOptions savedVrrTimingOptions{
        settings.value("vrrbufferpermille", 0).toInt(),
        settings.value("vrrtargethundredths", 0).toInt(),
        settings.value("vrrhistoryseconds", 0).toInt(),
        settings.value("vrrtoleranceus", 0).toInt()
    };
    m_VrrTimingOptions = savedVrrTimingOptions.resolved(vrrLatencyMode);
    const int savedPresetRevision = settings.value(SER_VRRTIMINGPRESETREVISION, 0).toInt();
    if (savedPresetRevision < CURRENT_VRR_TIMING_PRESET_REVISION) {
        // Saved presets had no separate preset/custom marker. Migrate only
        // the complete old tuple for the explicitly saved mode; any edited
        // value makes it custom and must survive the new preset defaults.
        const VrrTimingOptions previousPreset = savedPresetRevision == 4 ?
            (vrrLatencyMode == VLM_LOW_LATENCY ? VrrTimingOptions{500, 9900, 60, 500} :
             vrrLatencyMode == VLM_SMOOTH ? VrrTimingOptions{2000, 9995, 300, 500} :
                                          VrrTimingOptions{1000, 9950, 120, 500}) :
            savedPresetRevision == 3 ?
            (vrrLatencyMode == VLM_LOW_LATENCY ? VrrTimingOptions{500, 9900, 60, 500} :
             vrrLatencyMode == VLM_SMOOTH ? VrrTimingOptions{4000, 9995, 300, 500} :
                                          VrrTimingOptions{1000, 9950, 120, 500}) :
            savedPresetRevision == 2 ?
            (vrrLatencyMode == VLM_LOW_LATENCY ? VrrTimingOptions{500, 9900, 60, 500} :
             vrrLatencyMode == VLM_SMOOTH ? VrrTimingOptions{4000, 9995, 300, 250} :
                                          VrrTimingOptions{1000, 9950, 120, 500}) :
            savedPresetRevision == 1 ?
            (vrrLatencyMode == VLM_LOW_LATENCY ? VrrTimingOptions{500, 9500, 60, 500} :
             vrrLatencyMode == VLM_SMOOTH ? VrrTimingOptions{4000, 9900, 300, 250} :
                                          VrrTimingOptions{1000, 9750, 120, 500}) :
            (vrrLatencyMode == VLM_LOW_LATENCY ? VrrTimingOptions{500, 9900, 60, 500} :
             vrrLatencyMode == VLM_SMOOTH ? VrrTimingOptions{4000, 9999, 300, 250} :
                                          VrrTimingOptions{1000, 9950, 120, 500});
        if (haveSavedVrrLatencyMode &&
            savedVrrTimingOptions.bufferPerMille == previousPreset.bufferPerMille &&
            savedVrrTimingOptions.targetHundredths == previousPreset.targetHundredths &&
            savedVrrTimingOptions.historySeconds == previousPreset.historySeconds &&
            savedVrrTimingOptions.toleranceUs == previousPreset.toleranceUs) {
            m_VrrTimingOptions = VrrTimingOptions::preset(vrrLatencyMode);
            settings.setValue("vrrbufferpermille", vrrBufferPerMille());
            settings.setValue("vrrtargethundredths", vrrTargetHundredths());
            settings.setValue("vrrtoleranceus", vrrToleranceUs());
        }
        settings.setValue(SER_VRRTIMINGPRESETREVISION, CURRENT_VRR_TIMING_PRESET_REVISION);
    }
    fsrJudderRepair = settings.value(SER_FSRJUDDERREPAIR, false).toBool();
    smoothVrrFrameTiming = settings.value(SER_SMOOTHVRRFRAMETIMING, settings.value(SER_FRAMEPACING, true)).toBool();
    settings.remove("absorbvrrmicrostutter");
    highPerformanceGpuPower = settings.value(SER_HIGHPERFORMANCEGPUPOWER, false).toBool();
    traceVrrFrames = settings.value(SER_TRACEVRRFRAMES, false).toBool();
    settings.remove("vrrdiagnosticmode"); // Retired, unpublished timing comparison selector.
    gameOptimizations = settings.value(SER_GAMEOPTS, true).toBool();
    playAudioOnHost = settings.value(SER_HOSTAUDIO, false).toBool();
    multiController = settings.value(SER_MULTICONT, true).toBool();
    enableMdns = settings.value(SER_MDNS, true).toBool();
    quitAppAfter = settings.value(SER_QUITAPPAFTER, false).toBool();
    absoluteMouseMode = settings.value(SER_ABSMOUSEMODE, false).toBool();
    absoluteTouchMode = settings.value(SER_ABSTOUCHMODE, true).toBool();
    connectionWarnings = settings.value(SER_CONNWARNINGS, true).toBool();
    steamPerformanceOverlayWarning = settings.value(SER_STEAMOVERLAYWARNING, true).toBool();
    hideVrrBufferWarnings = settings.value(SER_HIDEVRRBUFFERWARNINGS, false).toBool();
    configurationWarnings = settings.value(SER_CONFWARNINGS, true).toBool();
    richPresence = settings.value(SER_RICHPRESENCE, true).toBool();
    gamepadMouse = settings.value(SER_GAMEPADMOUSE, true).toBool();
    detectNetworkBlocking = settings.value(SER_DETECTNETBLOCKING, true).toBool();
    showPerformanceOverlay = settings.value(SER_SHOWPERFOVERLAY, false).toBool();
    showFrametimeGraph = settings.value(SER_SHOWFRAMETIMEGRAPH, false).toBool();
    packetSize = settings.value(SER_PACKETSIZE, 0).toInt();
    pyroWavePaceMbps = settings.value(SER_PYROWAVEPACE, 0).toInt();
    swapMouseButtons = settings.value(SER_SWAPMOUSEBUTTONS, false).toBool();
    muteOnFocusLoss = settings.value(SER_MUTEONFOCUSLOSS, false).toBool();
    backgroundGamepad = settings.value(SER_BACKGROUNDGAMEPAD, false).toBool();
    reverseScrollDirection = settings.value(SER_REVERSESCROLL, false).toBool();
    swapFaceButtons = settings.value(SER_SWAPFACEBUTTONS, false).toBool();
    keepAwake = settings.value(SER_KEEPAWAKE, true).toBool();
    enableHdr = settings.value(SER_HDR, false).toBool();
    captureSysKeysMode = static_cast<CaptureSysKeysMode>(settings.value(SER_CAPTURESYSKEYS,
                                                         static_cast<int>(CaptureSysKeysMode::CSK_OFF)).toInt());
    steamControllerDriver = settings.value(SER_STEAMCONTROLLERDRIVER, true).toBool();
    steamControllerMotion = settings.value(SER_STEAMCONTROLLERMOTION, true).toBool();
    // Off by default: a Deck pad with motion makes Sunshine-family hosts pick a DualShock 4 or
    // DualSense instead of an Xbox controller, which changes the button prompts in games.
    steamDeckMotion = settings.value(SER_STEAMDECKMOTION, false).toBool();
    // Off by default: the Steam Input layout keeps the Deck's gyro on with an always-on gyro binding;
    // this is the fallback for when it does not.
    steamDeckKeepImuOn = settings.value(SER_STEAMDECKKEEPIMUON, false).toBool();
    // Off by default: the host gets a Steam Controller (or a touchpad pad), and the Deck's Steam
    // Input layout must leave the grips and trackpads unbound for the shortcut.
    steamDeckExtras = settings.value(SER_STEAMDECKEXTRAS, false).toBool();
    // Off by default: the Deck then takes Steam's haptic reports from a Vibepollo host, rumble included,
    // and Moonlight writes them to the Deck's controller. Needs the extras.
    steamDeckHaptics = settings.value(SER_STEAMDECKHAPTICS, false).toBool();
    steamControllerSplitPads = settings.value(SER_STEAMCONTROLLERSPLITPADS, true).toBool();
    steamControllerGrips = static_cast<SteamControllerGrips>(settings.value(SER_STEAMCONTROLLERGRIPS,
                                                             static_cast<int>(SteamControllerGrips::SCG_PADDLES)).toInt());
    steamControllerRumbleHold = qMax(0, settings.value(SER_STEAMCONTROLLERRUMBLEHOLD, 500).toInt());
    steamControllerStickStretch = settings.value(SER_STEAMCONTROLLERSTICKSTRETCH, false).toBool();
    steamControllerHapticBoost = qBound(0, settings.value(SER_STEAMCONTROLLERHAPTICBOOST, 0).toInt(), 30);
    steamControllerHapticPulseScale = qBound(100, settings.value(SER_STEAMCONTROLLERHAPTICPULSESCALE, 100).toInt(), 400);
    steamControllerHapticMasterGain = qBound(0, settings.value(SER_STEAMCONTROLLERHAPTICMASTERGAIN, 0).toInt(), 24);
    audioConfig = static_cast<AudioConfig>(settings.value(SER_AUDIOCFG,
                                                  static_cast<int>(AudioConfig::AC_STEREO)).toInt());
    videoCodecConfig = static_cast<VideoCodecConfig>(settings.value(SER_VIDEOCFG,
                                                  static_cast<int>(VideoCodecConfig::VCC_AUTO)).toInt());
    if (autoAdjustBitrate && videoCodecConfig == VCC_FORCE_PYROWAVE) {
        bitrateKbps = getDefaultPyroWaveBitrate(width, height, fps, enableYUV444, enableHdr);
    }
    // Retired optional transports must not be restored by old settings.
    settings.remove("pyrowavecompression");
    settings.remove("pyrowavehybrid");
    videoDecoderSelection = static_cast<VideoDecoderSelection>(settings.value(SER_VIDEODEC,
                                                  static_cast<int>(VideoDecoderSelection::VDS_AUTO)).toInt());
    rendererSelection = static_cast<RendererSelection>(settings.value(SER_RENDERER,
                                                  static_cast<int>(RendererSelection::RS_AUTO)).toInt());
    windowMode = static_cast<WindowMode>(settings.value(SER_WINDOWMODE,
                                                        // Try to load from the old preference value too
                                                        static_cast<int>(settings.value(SER_FULLSCREEN, true).toBool() ?
                                                                             recommendedFullScreenMode : WindowMode::WM_WINDOWED)).toInt());
    uiDisplayMode = static_cast<UIDisplayMode>(settings.value(SER_UIDISPLAYMODE,
                                               static_cast<int>(settings.value(SER_STARTWINDOWED, true).toBool() ? UIDisplayMode::UI_WINDOWED
                                                                                                                 : UIDisplayMode::UI_MAXIMIZED)).toInt());
    uiLastHostUuid = settings.value("ui/lastHostUuid").toString();
    uiReducedMotion = settings.value("ui/reducedMotion", false).toBool();
    uiControllerFullscreen = settings.value("ui/controllerFullscreen", true).toBool();
    language = static_cast<Language>(settings.value(SER_LANGUAGE,
                                                    static_cast<int>(Language::LANG_AUTO)).toInt());


    // Perform default settings updates as required based on last default version
    if (defaultVer < 1) {
#ifdef Q_OS_DARWIN
        // Update window mode setting on macOS from full-screen (old default) to borderless windowed (new default)
        if (windowMode == WindowMode::WM_FULLSCREEN) {
            windowMode = WindowMode::WM_FULLSCREEN_DESKTOP;
        }
#endif
    }
    if (defaultVer < 2) {
        if (windowMode == WindowMode::WM_FULLSCREEN && WMUtils::isRunningWayland()) {
            windowMode = WindowMode::WM_FULLSCREEN_DESKTOP;
        }
    }

    // Fixup VCC value to the new settings format with codec and HDR separate
    if (videoCodecConfig == VCC_FORCE_HEVC_HDR_DEPRECATED) {
        videoCodecConfig = VCC_AUTO;
        enableHdr = true;
    }
}

bool StreamingPreferences::retranslate()
{
    static QTranslator* translator = nullptr;

#if QT_VERSION < QT_VERSION_CHECK(5, 10, 0)
    if (m_QmlEngine != nullptr) {
        // Dynamic retranslation is not supported until Qt 5.10
        return false;
    }
#endif

    QTranslator* newTranslator = new QTranslator();
    QString languageSuffix = getSuffixFromLanguage(language);

    // Remove the old translator, even if we can't load a new one.
    // Otherwise we'll be stuck with the old translated values instead
    // of defaulting to English.
    if (translator != nullptr) {
        QCoreApplication::removeTranslator(translator);
        delete translator;
        translator = nullptr;
    }

    if (newTranslator->load(QString(":/languages/qml_") + languageSuffix)) {
        qInfo() << "Successfully loaded translation for" << languageSuffix;

        translator = newTranslator;
        QCoreApplication::installTranslator(translator);
    }
    else {
        qInfo() << "No translation available for" << languageSuffix;
        delete newTranslator;
    }

    if (m_QmlEngine != nullptr) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
        // This is a dynamic retranslation from the settings page.
        // We have to kick the QML engine into reloading our text.
        m_QmlEngine->retranslate();
#else
        // Unreachable below Qt 5.10 due to the check above
        Q_ASSERT(false);
#endif
    }
    else {
        // This is a translation from a non-QML context, which means
        // it is probably app startup. There's nothing to refresh.
    }

    return true;
}

QString StreamingPreferences::getSuffixFromLanguage(StreamingPreferences::Language lang)
{
    switch (lang)
    {
    case LANG_DE:
        return "de";
    case LANG_EN:
        return "en";
    case LANG_FR:
        return "fr";
    case LANG_ZH_CN:
        return "zh_CN";
    case LANG_NB_NO:
        return "nb_NO";
    case LANG_RU:
        return "ru";
    case LANG_ES:
        return "es";
    case LANG_JA:
        return "ja";
    case LANG_VI:
        return "vi";
    case LANG_TH:
        return "th";
    case LANG_KO:
        return "ko";
    case LANG_HU:
        return "hu";
    case LANG_NL:
        return "nl";
    case LANG_SV:
        return "sv";
    case LANG_TR:
        return "tr";
    case LANG_UK:
        return "uk";
    case LANG_ZH_TW:
        return "zh_TW";
    case LANG_PT:
        return "pt";
    case LANG_PT_BR:
        return "pt_BR";
    case LANG_EL:
        return "el";
    case LANG_IT:
        return "it";
    case LANG_HI:
        return "hi";
    case LANG_PL:
        return "pl";
    case LANG_CS:
        return "cs";
    case LANG_HE:
        return "he";
    case LANG_CKB:
        return "ckb";
    case LANG_LT:
        return "lt";
    case LANG_ET:
        return "et";
    case LANG_BG:
        return "bg";
    case LANG_EO:
        return "eo";
    case LANG_TA:
        return "ta";
    case LANG_AUTO:
    default:
        return QLocale::system().name();
    }
}

bool StreamingPreferences::benqGr10VrrRestart() const
{
    return QSettings().value(SER_BENQ_GR10_RESTART, false).toBool();
}

void StreamingPreferences::setBenqGr10VrrRestart(bool enabled)
{
    if (enabled != benqGr10VrrRestart()) {
        QSettings().setValue(SER_BENQ_GR10_RESTART, enabled);
        emit benqGr10VrrRestartChanged();
    }
}

void StreamingPreferences::save()
{
    QSettings settings;

    settings.setValue(SER_WIDTH, width);
    settings.setValue(SER_HEIGHT, height);
    settings.setValue(SER_FPS, fps);
    settings.setValue("fpspreset", static_cast<int>(fpsPreset));
    settings.setValue("customfps", customFps);
    settings.setValue(SER_BITRATE, bitrateKbps);
    settings.setValue(SER_AUTOADJUSTBITRATE, autoAdjustBitrate);
    settings.setValue(SER_VSYNC, enableVsync);
    settings.setValue(SER_ENABLEVRR, enableVrr);
    settings.setValue("ultralowlatencyvrr", ultraLowLatencyVrr);
    settings.setValue(SER_VRRLATENCYMODE, vrrLatencyMode);
    settings.setValue(SER_VRRTIMINGPRESETREVISION, CURRENT_VRR_TIMING_PRESET_REVISION);
    settings.setValue("vrrbufferpermille", vrrBufferPerMille());
    settings.setValue("vrrtargethundredths", vrrTargetHundredths());
    settings.setValue("vrrhistoryseconds", vrrHistorySeconds());
    settings.setValue("vrrtoleranceus", vrrToleranceUs());
    settings.remove("vrrlatencyoscillation");
    settings.remove("gamescopemailbox"); // Retired Mailbox A/B experiment.
    settings.remove("gamescoperepaint");
    settings.remove("gamescopeforcecomposition");
    settings.setValue(SER_SMOOTHVRRFRAMETIMING, smoothVrrFrameTiming);
    settings.setValue(SER_FSRJUDDERREPAIR, fsrJudderRepair);
    settings.setValue(SER_HIGHPERFORMANCEGPUPOWER, highPerformanceGpuPower);
    settings.setValue(SER_TRACEVRRFRAMES, traceVrrFrames);
    settings.remove("v2queue"); // The interval queue is now the production policy.
    settings.setValue(SER_GAMEOPTS, gameOptimizations);
    settings.setValue(SER_HOSTAUDIO, playAudioOnHost);
    settings.setValue(SER_MULTICONT, multiController);
    settings.setValue(SER_MDNS, enableMdns);
    settings.setValue(SER_QUITAPPAFTER, quitAppAfter);
    settings.setValue(SER_ABSMOUSEMODE, absoluteMouseMode);
    settings.setValue(SER_ABSTOUCHMODE, absoluteTouchMode);
    settings.setValue(SER_CONNWARNINGS, connectionWarnings);
    settings.setValue(SER_STEAMOVERLAYWARNING, steamPerformanceOverlayWarning);
    settings.setValue(SER_HIDEVRRBUFFERWARNINGS, hideVrrBufferWarnings);
    settings.setValue(SER_CONFWARNINGS, configurationWarnings);
    settings.setValue(SER_RICHPRESENCE, richPresence);
    settings.setValue(SER_GAMEPADMOUSE, gamepadMouse);
    settings.setValue(SER_PACKETSIZE, packetSize);
    settings.setValue(SER_PYROWAVEPACE, pyroWavePaceMbps);
    settings.setValue(SER_DETECTNETBLOCKING, detectNetworkBlocking);
    settings.setValue(SER_SHOWPERFOVERLAY, showPerformanceOverlay);
    settings.setValue(SER_SHOWFRAMETIMEGRAPH, showFrametimeGraph);
    settings.setValue(SER_AUDIOCFG, static_cast<int>(audioConfig));
    settings.setValue(SER_HDR, enableHdr);
    settings.setValue(SER_YUV444, enableYUV444);
    settings.setValue(SER_VIDEOCFG, static_cast<int>(videoCodecConfig));
    settings.remove("pyrowavecompression");
    settings.remove("pyrowavehybrid");
    settings.setValue(SER_VIDEODEC, static_cast<int>(videoDecoderSelection));
    settings.setValue(SER_RENDERER, static_cast<int>(rendererSelection));
    settings.setValue(SER_WINDOWMODE, static_cast<int>(windowMode));
    settings.setValue(SER_UIDISPLAYMODE, static_cast<int>(uiDisplayMode));
    settings.setValue("ui/lastHostUuid", uiLastHostUuid);
    settings.setValue("ui/reducedMotion", uiReducedMotion);
    settings.setValue("ui/controllerFullscreen", uiControllerFullscreen);
    settings.setValue(SER_LANGUAGE, static_cast<int>(language));
    settings.setValue(SER_DEFAULTVER, CURRENT_DEFAULT_VER);
    settings.setValue(SER_SWAPMOUSEBUTTONS, swapMouseButtons);
    settings.setValue(SER_MUTEONFOCUSLOSS, muteOnFocusLoss);
    settings.setValue(SER_BACKGROUNDGAMEPAD, backgroundGamepad);
    settings.setValue(SER_REVERSESCROLL, reverseScrollDirection);
    settings.setValue(SER_SWAPFACEBUTTONS, swapFaceButtons);
    settings.setValue(SER_CAPTURESYSKEYS, captureSysKeysMode);
    settings.setValue(SER_KEEPAWAKE, keepAwake);
    settings.setValue(SER_STEAMCONTROLLERDRIVER, steamControllerDriver);
    settings.setValue(SER_STEAMCONTROLLERMOTION, steamControllerMotion);
    settings.setValue(SER_STEAMDECKKEEPIMUON, steamDeckKeepImuOn);
    settings.setValue(SER_STEAMDECKMOTION, steamDeckMotion);
    settings.setValue(SER_STEAMDECKEXTRAS, steamDeckExtras);
    settings.setValue(SER_STEAMDECKHAPTICS, steamDeckHaptics);
    settings.setValue(SER_STEAMCONTROLLERSPLITPADS, steamControllerSplitPads);
    settings.setValue(SER_STEAMCONTROLLERGRIPS, static_cast<int>(steamControllerGrips));
    settings.setValue(SER_STEAMCONTROLLERRUMBLEHOLD, steamControllerRumbleHold);
    settings.setValue(SER_STEAMCONTROLLERSTICKSTRETCH, steamControllerStickStretch);
    settings.setValue(SER_STEAMCONTROLLERHAPTICBOOST, steamControllerHapticBoost);
    settings.setValue(SER_STEAMCONTROLLERHAPTICPULSESCALE, steamControllerHapticPulseScale);
    settings.setValue(SER_STEAMCONTROLLERHAPTICMASTERGAIN, steamControllerHapticMasterGain);
}

void StreamingPreferences::setDiagnosticsStatus(const QString& message)
{
    m_DiagnosticsStatus = message;
    emit diagnosticsChanged();
}

void StreamingPreferences::openDiagnosticsFolder()
{
    const auto root = DiagnosticCapture::rootDirectory();
    if (root.isEmpty() || !QDir().mkpath(root) || !QDesktopServices::openUrl(QUrl::fromLocalFile(root)))
        setDiagnosticsStatus(tr("Unable to open the diagnostics folder: %1").arg(root));
    else
        setDiagnosticsStatus(tr("Diagnostics folder: %1").arg(QDir::toNativeSeparators(root)));
}

void StreamingPreferences::exportLatestDiagnostics()
{
    if (m_ExportingDiagnostics) return;
    m_ExportingDiagnostics = true;
    setDiagnosticsStatus(tr("Exporting the latest diagnostic recording..."));
    const auto root = DiagnosticCapture::rootDirectory();
    // Trace ZIPs can be large. Keep export I/O out of both the GUI and pacing.
    struct ExportResult { QString destination, error; };
    const auto result = std::make_shared<ExportResult>();
    auto thread = QThread::create([root, result] {
        result->destination = DiagnosticCapture::exportLatest(root, result->error);
    });
    connect(thread, &QThread::finished, this, [this, root, result] {
        m_ExportingDiagnostics = false;
        setDiagnosticsStatus(result->destination.isEmpty() ? result->error :
            tr("Exported: %1").arg(QDir::toNativeSeparators(result->destination)));
        if (!result->destination.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(root));
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    // Finish the atomic export on normal application exit. The worker never
    // dereferences preferences; Qt discards the UI callback if they are gone.
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, thread, [thread] { thread->wait(); });
    thread->start();
}

QVariantList StreamingPreferences::getFpsChoices(const QVariantList& refreshRates, bool belowRefresh) const
{
    std::vector<int> rates;
    rates.reserve(refreshRates.size());
    for (const QVariant& value : refreshRates) {
        bool ok = false;
        const int refreshHz = value.toInt(&ok);
        if (ok && refreshHz > 0) {
            rates.push_back(refreshHz);
        }
    }

    const auto choices = VrrRatePolicy::buildChoices(rates, fps, belowRefresh);
    QVariantList result;
    for (const VrrFpsChoice& choice : choices) {
        QVariantMap item;
        item.insert("video_fps", QString::number(choice.fps));
        item.insert("is_custom", choice.kind == VrrFpsChoiceKind::Custom);

        switch (choice.kind) {
        case VrrFpsChoiceKind::Fixed:
            item.insert("kind", "fixed");
            break;
        case VrrFpsChoiceKind::Custom:
            item.insert("kind", "custom");
            break;
        }

        result.append(item);
    }

    if (customFps && std::none_of(choices.begin(), choices.end(), [](const auto& choice) {
            return choice.kind == VrrFpsChoiceKind::Custom;
        })) {
        result.append(QVariantMap{{"video_fps", QString::number(fps)}, {"is_custom", true}, {"kind", "custom"}});
    }
    return result;
}

bool StreamingPreferences::isMaximumFpsPreset(int selectedFps, int refreshHz) const
{
    return refreshHz > 1 && selectedFps == (enableVrr ? VrrRatePolicy::vrrRateForRefresh(refreshHz) : refreshHz);
}

int StreamingPreferences::resolvePresetFps(int selectedFps, int refreshHz) const
{
    if (customFps || refreshHz < 2 || fpsPreset == ExplicitFpsPreset) return selectedFps;
    const int below = VrrRatePolicy::vrrRateForRefresh(refreshHz);
    if (fpsPreset == LegacyFpsPreset && selectedFps != refreshHz &&
            !(savedBelowRefresh && selectedFps == below)) return selectedFps;
    return enableVrr && below > 0 ? below : refreshHz;
}

int StreamingPreferences::fpsAfterVrrToggle(int refreshHz, bool enabled) const
{
    if (fpsPreset == MaximumFpsPreset && refreshHz > 1) {
        return enabled ? VrrRatePolicy::vrrRateForRefresh(refreshHz) : refreshHz;
    }
    return VrrRatePolicy::rateAfterVrrToggle(fps, refreshHz, enabled);
}

int StreamingPreferences::getDefaultBitrate(int width, int height, int fps, bool yuv444)
{
    // Don't scale bitrate linearly beyond 60 FPS. It's definitely not a linear
    // bitrate increase for frame rate once we get to values that high.
    float frameRateFactor = (fps <= 60 ? fps : (qSqrt(fps / 60.f) * 60.f)) / 30.f;

    // TODO: Collect some empirical data to see if these defaults make sense.
    // We're just using the values that the Shield used, as we have for years.
    static const struct resTable {
        int pixels;
        int factor;
    } resTable[] {
        { 640 * 360, 1 },
        { 854 * 480, 2 },
        { 1280 * 720, 5 },
        { 1920 * 1080, 10 },
        { 2560 * 1440, 20 },
        { 3840 * 2160, 40 },
        { -1, -1 },
    };

    // Calculate the resolution factor by linear interpolation of the resolution table
    float resolutionFactor;
    int pixels = width * height;
    for (int i = 0;; i++) {
        if (pixels == resTable[i].pixels) {
            // We can bail immediately for exact matches
            resolutionFactor = resTable[i].factor;
            break;
        }
        else if (pixels < resTable[i].pixels) {
            if (i == 0) {
                // Never go below the lowest resolution entry
                resolutionFactor = resTable[i].factor;
            }
            else {
                // Interpolate between the entry greater than the chosen resolution (i) and the entry less than the chosen resolution (i-1)
                resolutionFactor = ((float)(pixels - resTable[i-1].pixels) / (resTable[i].pixels - resTable[i-1].pixels)) * (resTable[i].factor - resTable[i-1].factor) + resTable[i-1].factor;
            }
            break;
        }
        else if (resTable[i].pixels == -1) {
            // Never go above the highest resolution entry
            resolutionFactor = resTable[i-1].factor;
            break;
        }
    }

    if (yuv444) {
        // This is rough estimation based on the fact that 4:4:4 doubles the amount of raw YUV data compared to 4:2:0
        resolutionFactor *= 2;
    }

    return qRound(resolutionFactor * frameRateFactor) * 1000;
}

int StreamingPreferences::getDefaultPyroWaveBitrate(int width, int height, int fps, bool yuv444, bool hdr)
{
    return PyroWaveCalibration::defaultWireKbps(width, height, fps, yuv444, hdr);
}

void StreamingPreferences::applyVrrPreset(int mode)
{
    if (mode < VLM_SMOOTH || mode > VLM_LOW_LATENCY) return;
    vrrLatencyMode = mode;
    m_VrrTimingOptions = VrrTimingOptions::preset(mode);
    emit vrrLatencyModeChanged();
    emit vrrTimingChanged();
}

void StreamingPreferences::setVrrBufferPerMille(int value)
{
    value = qBound(250, value, 4000);
    if (value == vrrBufferPerMille()) return;
    m_VrrTimingOptions.bufferPerMille = value;
    emit vrrTimingChanged();
}

void StreamingPreferences::setVrrTargetHundredths(int value)
{
    value = qBound(9000, value, 9999);
    if (value == vrrTargetHundredths()) return;
    m_VrrTimingOptions.targetHundredths = value;
    emit vrrTimingChanged();
}

void StreamingPreferences::setVrrHistorySeconds(int value)
{
    value = qBound(10, value, 300);
    if (value == vrrHistorySeconds()) return;
    m_VrrTimingOptions.historySeconds = value;
    emit vrrTimingChanged();
}

void StreamingPreferences::setVrrToleranceUs(int value)
{
    value = VrrTimingOptions::resolvedTolerance(value);
    if (value == vrrToleranceUs()) return;
    m_VrrTimingOptions.toleranceUs = value;
    emit vrrTimingChanged();
}

void StreamingPreferences::rememberUiSelection(const QString& hostUuid, int appId)
{
    if (hostUuid.isEmpty()) return;
    QSettings settings;
    uiLastHostUuid = hostUuid;
    settings.setValue("ui/lastHostUuid", hostUuid);
    if (appId > 0) settings.setValue("ui/selectedApps/" + hostUuid, appId);
    emit uiPreferencesChanged();
}

int StreamingPreferences::selectedUiApp(const QString& hostUuid) const
{
    return QSettings().value("ui/selectedApps/" + hostUuid, 0).toInt();
}

QVariantList StreamingPreferences::recentUiApps(const QString& hostUuid) const
{
    if (hostUuid.isEmpty()) return {};
    // INI settings can deserialize integer list entries as strings. Return a
    // canonical list so history identity and deduplication survive a restart.
    QVariantList history;
    const auto stored = QSettings().value("ui/recentApps/" + hostUuid).toList();
    for (const auto& value : stored) {
        bool ok = false;
        const int id = value.toInt(&ok);
        if (ok && id > 0 && !history.contains(id)) history.append(id);
        if (history.size() == 20) break;
    }
    return history;
}

void StreamingPreferences::recordUiPlay(const QString& hostUuid, int appId)
{
    if (hostUuid.isEmpty() || appId <= 0) return;
    auto history = recentUiApps(hostUuid);
    history.removeAll(appId);
    history.prepend(appId);
    // Keep successful-session order even if the system clock moves backwards.
    while (history.size() > 20) history.removeLast();
    QSettings().setValue("ui/recentApps/" + hostUuid, history);
    emit recentUiAppsChanged(hostUuid);
}

static QString appVideoSettingsKey(const QString& hostUuid, int appId)
{
    if (hostUuid.isEmpty() || appId <= 0) return {};
    return QStringLiteral("stream/appVideo/%1/%2").arg(hostUuid).arg(appId);
}

static QVariantMap validatedAppVideoOverrides(const QVariantMap& overrides)
{
    QVariantMap result;
    const auto resolution = overrides.value(QStringLiteral("resolution")).toSize();
    if (resolution.width() >= 256 && resolution.width() <= 8192 &&
            resolution.height() >= 256 && resolution.height() <= 8192) {
        result.insert(QStringLiteral("resolution"), resolution);
    }
    const int fps = overrides.value(QStringLiteral("fps")).toInt();
    if (fps >= 10 && fps <= 9999) {
        result.insert(QStringLiteral("fps"), fps);
    }
    const int bitrate = overrides.value(QStringLiteral("bitrateKbps")).toInt();
    if (bitrate >= 500 && bitrate <= 3000000) {
        result.insert(QStringLiteral("bitrateKbps"), bitrate);
    }
    const auto hdr = overrides.value(QStringLiteral("hdr"));
    if (hdr.userType() == QMetaType::Bool) {
        result.insert(QStringLiteral("hdr"), hdr.toBool());
    }
    return result;
}

QVariantMap StreamingPreferences::appVideoOverrides(const QString& hostUuid, int appId) const
{
    const QString key = appVideoSettingsKey(hostUuid, appId);
    if (key.isEmpty()) return {};
    return validatedAppVideoOverrides(QSettings().value(key).toMap());
}

void StreamingPreferences::saveAppVideoOverrides(const QString& hostUuid, int appId, const QVariantMap& overrides)
{
    const QString key = appVideoSettingsKey(hostUuid, appId);
    if (key.isEmpty()) return;

    QSettings settings;
    const auto validated = validatedAppVideoOverrides(overrides);
    if (validated.isEmpty()) settings.remove(key);
    else settings.setValue(key, validated);
    emit appVideoOverridesChanged(hostUuid, appId);
}

StreamingPreferences::StreamVideoSettings StreamingPreferences::videoSettingsForApp(const QString& hostUuid, int appId) const
{
    const auto overrides = appVideoOverrides(hostUuid, appId);
    return {
        overrides.value(QStringLiteral("resolution"), QSize(width, height)).toSize(),
        overrides.value(QStringLiteral("fps"), fps).toInt(),
        overrides.value(QStringLiteral("bitrateKbps"), bitrateKbps).toInt(),
        overrides.value(QStringLiteral("hdr"), enableHdr).toBool(),
        overrides.contains(QStringLiteral("bitrateKbps")),
        overrides.contains(QStringLiteral("fps")),
    };
}
