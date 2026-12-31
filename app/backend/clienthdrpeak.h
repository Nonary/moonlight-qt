#pragma once

#include <QByteArray>
#include <QRect>
#include <QString>
#include <QVector>

#include <cmath>
#include <optional>

class QDir;
class QScreen;

struct ClientHdrPeak
{
    static constexpr int kVersion = 1;
    static int versionFromServerInfo(const QString& serverInfo, const QString& hostId);

    int calibratedNits = 0;
    int edidNits = 0;

    static std::optional<int> normalizeNits(double nits)
    {
        if (!std::isfinite(nits) || nits < 1.0 || nits > 100000.0) return std::nullopt;
        return static_cast<int>(std::round(nits));
    }

    static QString queryArgs(const QString& verb, int hostVersion, bool hdrEnabled,
                             const ClientHdrPeak& peak)
    {
        if (hostVersion != kVersion || !hdrEnabled ||
            (verb != QStringLiteral("launch") && verb != QStringLiteral("resume"))) {
            return {};
        }
        QString args;
        if (normalizeNits(peak.calibratedNits)) {
            args += QStringLiteral("&clientHdrPeakCalibrated=") + QString::number(peak.calibratedNits);
        }
        if (normalizeNits(peak.edidNits)) {
            args += QStringLiteral("&clientHdrPeakEdid=") + QString::number(peak.edidNits);
        }
        return args;
    }

    static std::optional<int> parseMhc2PeakNits(const QByteArray& iccBytes);
    static std::optional<int> parseEdidPeakNits(const QByteArray& edidBytes);
    static QString normalizeLinuxConnector(const QString& name);
    static std::optional<int> linuxPeakNits(const QString& name, const QDir& drmDir);
    static bool isSafeProfileName(const QString& name);
    static bool matchesProbe(const QRect& screen, const QVector<QRect>& displays, int probeIndex);
    static ClientHdrPeak collect(const QScreen* screen, int probeIndex);
};

// Copied into the connection worker after the GUI thread resolves the launch display.
struct ClientHdrPeakReport
{
    int hostVersion = 0;
    ClientHdrPeak peak;

    QString launchHdrArgs(const QString& verb, bool tenBit) const
    {
        if (!tenBit) return {};
        return QStringLiteral("&hdrMode=1&clientHdrCapVersion=0&clientHdrCapSupportedFlagsInUint32=0"
                              "&clientHdrCapMetaDataId=NV_STATIC_METADATA_TYPE_1&clientHdrCapDisplayData=0x0x0x0x0x0x0x0x0x0x0")
            + ClientHdrPeak::queryArgs(verb, hostVersion, tenBit, peak);
    }
};
