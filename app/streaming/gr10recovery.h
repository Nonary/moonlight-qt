#pragma once

#include <QByteArray>
#include <QString>
#include <atomic>
#include <functional>

// Synchronous worker. All hardware operations are performed off the UI thread.
class Gr10Recovery
{
public:
    struct Hooks {
        QString sysRoot = QStringLiteral("/sys");
        QString devRoot = QStringLiteral("/dev");
        QString stateDir;
        std::function<int(const QString&, unsigned)> capability;
        std::function<int(const QString&, int, int, const std::function<bool()>&)> reset;
        std::function<QString()> ethernet;
        std::function<qint64()> nowMs;
        std::function<void(int)> sleepMs;
    };

    static QString run(const std::atomic_bool& cancelled, Hooks hooks);
    static QString run(const std::atomic_bool& cancelled) { return run(cancelled, Hooks{}); }
    // -1 absent, 0 present but inaccessible, 1 available. This does not reset anything.
    static int deviceAccess();
};
