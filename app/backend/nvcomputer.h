#pragma once

#include "nvhttp.h"
#include "nvaddress.h"

#include <QThread>
#include <QReadWriteLock>
#include <QSettings>
#include <QRunnable>

class CopySafeReadWriteLock : public QReadWriteLock
{
public:
    CopySafeReadWriteLock() = default;

    // Don't actually copy the QReadWriteLock
    CopySafeReadWriteLock(const CopySafeReadWriteLock&) : QReadWriteLock() {}
    CopySafeReadWriteLock& operator=(const CopySafeReadWriteLock &) { return *this; }
};

class NvComputer
{
    friend class PcMonitorThread;
    friend class ComputerManager;
    friend class PendingQuitTask;

private:
    void sortAppList();

    // Caller holds this host's write lock and has stable access to that.
    bool updateLocked(const NvComputer& that);

    bool updateAppList(QVector<NvApp> newAppList);

    bool pendingQuit;

public:
    NvComputer() = default;

    // Caller is responsible for synchronizing read access to the other host
    NvComputer(const NvComputer&) = default;

    // Caller is responsible for synchronizing read access to the other host
    NvComputer& operator=(const NvComputer &) = default;

    NvComputer snapshot() const
    {
        QReadLocker guard(&lock);
        return *this;
    }

    explicit NvComputer(NvHTTP& http, QString serverInfo, quint64 requestSequence);

    explicit NvComputer(QSettings& settings);

    void
    setRemoteAddress(QHostAddress);

    bool
    update(const NvComputer& that);

    // Caller holds the host write lock. A mismatched address can be retried
    // before the entire host is marked offline.
    enum class ServerInfoFailure { IdentityMismatch, Offline };
    bool invalidateServerInfoLocked(quint64 sequence, ServerInfoFailure failure);

    bool
    wake() const;

    enum ReachabilityType
    {
        RI_UNKNOWN,
        RI_LAN,
        RI_VPN,
    };

    ReachabilityType
    getActiveAddressReachability() const;

    QVector<NvAddress>
    uniqueAddresses() const;

    void
    serialize(QSettings& settings, bool serializeApps) const;

    // Caller is responsible for synchronizing read access to both hosts
    bool
    isEqualSerialized(const NvComputer& that) const;

    enum PairState
    {
        PS_UNKNOWN,
        PS_PAIRED,
        PS_NOT_PAIRED
    };

    enum ComputerState
    {
        CS_UNKNOWN,
        CS_ONLINE,
        CS_OFFLINE
    };

    // Ephemeral traits
    // Order concurrent discovery and polling results by request, even when
    // a newer result leaves all the visible fields unchanged.
    quint64 serverInfoSequence = 0;
    ComputerState state;
    PairState pairState;
    NvAddress activeAddress;
    uint16_t activeHttpsPort;
    int currentGameId;
    QString gfeVersion;
    QString appVersion;
    QVector<NvDisplayMode> displayModes;
    int maxLumaPixelsHEVC;
    int serverCodecModeSupport;
    // Ephemeral host capability. This is intentionally not serialized: it is
    // re-read from serverinfo so stale hosts cannot enable the launch field.
    int clientHdrPeakVersion = 0;
    // Optional paired-host /serverinfo extension; zero means unknown.
    pyrowave::bandwidth::transport_t pyrowaveTransport;
    uint32_t pyrowaveHostLinkMbps = 0;
    bool pyrowaveCalibrationSupported = false;
    // Caller holds the computer lock while inspecting discovery state.
    bool canCalibratePyroWave() const {
        return state == CS_ONLINE && pairState == PS_PAIRED && currentGameId == 0 &&
               (serverCodecModeSupport & SCM_PYROWAVE) && pyrowaveCalibrationSupported;
    }
    // Compression is opt-in and requires an exact protocol version match.
    uint32_t pyrowaveCompressionVersion = 0;
    QString gpuModel;
    bool isSupportedServerVersion;
    // Optional /serverinfo extension; absent fields never imply integration.
    bool sleepActionSupportedAndAllowed = false;
    bool frameLimiterSupported = false;
    bool frameLimiterEnabled = false;
    bool virtualDisplayFrameLimiterEnabled = false;
    uint32_t frameLimiterFpsLimitMilliHz = 0;

    // Persisted traits
    NvAddress localAddress;
    NvAddress remoteAddress;
    NvAddress ipv6Address;
    NvAddress manualAddress;
    QByteArray macAddress;
    QString name;
    bool hasCustomName;
    QString uuid;
    QSslCertificate serverCert;
    QVector<NvApp> appList;
    bool appListFetchCompleted = false;
    bool appListFetchFailed = false;
    bool isNvidiaServerSoftware;
    // Remember to update isEqualSerialized() when adding fields here!

    // Synchronization
    mutable CopySafeReadWriteLock lock;

private:
    uint16_t externalPort;
};
