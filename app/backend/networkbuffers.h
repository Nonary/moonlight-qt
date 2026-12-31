#pragma once

#include <QObject>
#include <QString>
#include <QHostAddress>

// Detects and fixes undersized Windows adapter receive rings for PyroWave,
// and reports wired link speeds for PyroWave calibration and stream setup.
class NetworkBuffers : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool needsFix READ needsFix NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString problemText READ problemText NOTIFY changed)
    Q_PROPERTY(QString fixDescription READ fixDescription CONSTANT)
    Q_PROPERTY(QString message READ message NOTIFY changed)

public:
    explicit NetworkBuffers(QObject* parent = nullptr);

#ifdef Q_OS_WIN
    // Warn when a Windows adapter may drop PyroWave packets before Moonlight sees them.
    static QString launchWarning();
#endif

    // The speed of the fastest connected wired link in Mbps, or 0 when none is
    // connected or its speed is unknown. wirelessConnected, when given, reports
    // whether a wireless adapter is connected.
    static int wiredLinkMbps(bool* wirelessConnected = nullptr);
    // Speed of the wired interface actually routed to the selected host.
    static int routedWiredLinkMbps(const QHostAddress& host);

    bool needsFix() const { return m_NeedsFix; }
    bool busy() const { return m_Busy; }
    QString problemText() const { return m_ProblemText; }
    QString fixDescription() const;
    QString message() const { return m_Message; }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void apply();
    Q_INVOKABLE void copyCommand();

signals:
    void changed();

private:
#ifdef Q_OS_WIN
    void finishApply(bool started, bool cancelled, unsigned long exitCode);
    QString m_WindowsScript;
#endif

    bool m_NeedsFix = false;
    bool m_Busy = false;
    QString m_ProblemText;
    QString m_Message;
};
