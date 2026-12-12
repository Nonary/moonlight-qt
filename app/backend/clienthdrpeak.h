#pragma once

#include <QByteArray>
#include <QString>

#include <cmath>
#include <optional>

class QScreen;

struct ClientHdrPeak
{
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
        if (hostVersion != 1 || !hdrEnabled ||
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
    static ClientHdrPeak collect(const QScreen* screen);
};
