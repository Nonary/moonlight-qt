#pragma once

#include <QList>
#include <QString>

#define THROW_BAD_ALLOC_IF_NULL(x) \
    if ((x) == nullptr) throw std::bad_alloc()

namespace WMUtils {
    bool isRunningX11();
    bool allowsGamescopeStartupReserveCache();
    bool isRunningNvidiaProprietaryDriverX11();
    bool supportsDesktopGLWithEGL();
    bool isRunningWayland();
    bool isRunningWindowManager();
    bool isRunningDesktopEnvironment();
#ifdef Q_OS_LINUX
    inline bool isGamescopeDesktop() {
        return qgetenv("XDG_CURRENT_DESKTOP").toLower().split(':').contains("gamescope") ||
               qgetenv("XDG_SESSION_DESKTOP").toLower() == "gamescope";
    }
#endif
    QString getDrmCardOverride();
    bool isGpuSlow();
}

namespace Utils {
    // Session boundaries only: never drain the logger from a logging task or
    // the frame delivery path.
    void flushLogs();

    template <typename T>
    bool getEnvironmentVariableOverride(const char* name, T* value) {
        bool ok;
        *value = (T)qEnvironmentVariableIntValue(name, &ok);
        return ok;
    }
}
