#include "clienthdrpeak.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QScreen>
#include <QtEndian>
#include <QXmlStreamReader>

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(Q_OS_LINUX) || defined(Q_OS_WIN32)
#include "SDL_compat.h"
#endif

#ifdef Q_OS_WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <Icm.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <vector>
#endif

namespace
{

constexpr qsizetype kMaxProfileBytes = 32 * 1024 * 1024;
constexpr qsizetype kMaxEdidBytes = 32 * 1024;

quint32 readBe32(const QByteArray& bytes, qsizetype offset)
{
    return qFromBigEndian<quint32>(bytes.constData() + offset);
}

bool validProfileDateTime(const QByteArray& icc)
{
    const auto field = [&](int offset) { return qFromBigEndian<quint16>(icc.constData() + offset); };
    return QDate::isValid(field(24), field(26), field(28)) &&
           QTime::isValid(field(30), field(32), field(34));
}

bool validEdidChecksum(const uchar* block)
{
    uchar sum = 0;
    for (int i = 0; i < 128; ++i) sum = uchar(sum + block[i]);
    return sum == 0;
}

#ifdef Q_OS_WIN32
using Microsoft::WRL::ComPtr;

QString findMonitorDeviceAtOrigin(const QPoint& origin)
{
    struct Search { QPoint origin; QString device; bool ambiguous = false; } s{origin, {}, false};
    const BOOL complete = EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR mon, HDC, LPRECT, LPARAM data) -> BOOL {
        auto* s = reinterpret_cast<Search*>(data);
        MONITORINFOEXW mi = {};
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(mon, &mi)) return FALSE;
        if (mi.rcMonitor.left == s->origin.x() && mi.rcMonitor.top == s->origin.y()) {
            if (!s->device.isEmpty()) { s->ambiguous = true; return FALSE; }
            s->device = QString::fromWCharArray(mi.szDevice);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&s));
    return !complete || s.ambiguous ? QString() : s.device;
}

std::optional<int> readWindowsMhc2Peak(LUID targetAdapter, UINT32 sourceId)
{
    HMODULE mscms = LoadLibraryExW(L"mscms.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!mscms) return std::nullopt;
    auto freeLib = [mscms]() { FreeLibrary(mscms); };

    using GetScopeFn = HRESULT(WINAPI*)(LUID, UINT32, WCS_PROFILE_MANAGEMENT_SCOPE*);
    using GetDefaultFn = HRESULT(WINAPI*)(WCS_PROFILE_MANAGEMENT_SCOPE, LUID, UINT32,
                                          COLORPROFILETYPE, COLORPROFILESUBTYPE, LPWSTR*);
    using GetDirFn = BOOL(WINAPI*)(PCWSTR, PWSTR, PDWORD);
    auto getScope = reinterpret_cast<GetScopeFn>(GetProcAddress(mscms, "ColorProfileGetDisplayUserScope"));
    auto getDefault = reinterpret_cast<GetDefaultFn>(GetProcAddress(mscms, "ColorProfileGetDisplayDefault"));
    auto getDir = reinterpret_cast<GetDirFn>(GetProcAddress(mscms, "GetColorDirectoryW"));

    WCS_PROFILE_MANAGEMENT_SCOPE scope = WCS_PROFILE_MANAGEMENT_SCOPE_SYSTEM_WIDE;
    LPWSTR rawName = nullptr;
    if (!getScope || !getDefault || getScope(targetAdapter, sourceId, &scope) != S_OK ||
        (scope != WCS_PROFILE_MANAGEMENT_SCOPE_SYSTEM_WIDE && scope != WCS_PROFILE_MANAGEMENT_SCOPE_CURRENT_USER) ||
        getDefault(scope, targetAdapter, sourceId, CPT_ICC, CPST_EXTENDED_DISPLAY_COLOR_MODE, &rawName) != S_OK ||
        !rawName) {
        if (rawName) LocalFree(rawName);
        freeLib();
        return std::nullopt;
    }

    const QString profileName = QString::fromWCharArray(rawName);
    LocalFree(rawName);
    if (!ClientHdrPeak::isSafeProfileName(profileName)) { freeLib(); return std::nullopt; }

    wchar_t dirBuf[MAX_PATH] = {};
    DWORD dirSize = sizeof(dirBuf);
    QString colorDir;
    if (getDir && getDir(nullptr, dirBuf, &dirSize)) {
        colorDir = QString::fromWCharArray(dirBuf);
    } else if (const UINT n = GetSystemWindowsDirectoryW(dirBuf, MAX_PATH); n > 0 && n < MAX_PATH) {
        colorDir = QString::fromWCharArray(dirBuf, int(n)) + QStringLiteral("\\System32\\spool\\drivers\\color");
    }
    freeLib();
    if (colorDir.isEmpty()) return std::nullopt;

    const QString fullPath = colorDir + QLatin1Char('\\') + profileName;
    // Inspect and read the same file handle, without following a profile link.
    HANDLE file = CreateFileW(reinterpret_cast<const wchar_t*>(fullPath.utf16()), GENERIC_READ,
                              FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return std::nullopt;

    BY_HANDLE_FILE_INFORMATION info = {};
    QByteArray bytes;
    if (GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        info.nFileSizeHigh == 0 && info.nFileSizeLow >= 132 && info.nFileSizeLow <= kMaxProfileBytes) {
        bytes.resize(int(info.nFileSizeLow));
        DWORD read = 0;
        if (!ReadFile(file, bytes.data(), info.nFileSizeLow, &read, nullptr) || read != info.nFileSizeLow) {
            bytes.clear();
        }
    }
    CloseHandle(file);
    return ClientHdrPeak::parseMhc2PeakNits(bytes);
}
#endif

}

int ClientHdrPeak::versionFromServerInfo(const QString& serverInfo, const QString& hostId)
{
    if (hostId.trimmed().isEmpty()) return 0;
    QXmlStreamReader xml(serverInfo);
    if (!xml.readNextStartElement() || xml.name() != QStringLiteral("root") ||
        !xml.namespaceUri().isEmpty()) return 0;
    int version = 0;
    bool matchedHost = false;
    while (xml.readNextStartElement()) {
        // Discovery takes the first uniqueid anywhere in the response. Only
        // trust a capability from the same, unambiguous top-level host.
        if (xml.name() == QStringLiteral("uniqueid") && xml.namespaceUri().isEmpty()) {
            if (matchedHost || xml.readElementText() != hostId) return 0;
            matchedHost = true;
        }
        else if (xml.name() == QStringLiteral("ClientHdrPeakVersion") && xml.namespaceUri().isEmpty()) {
            if (version || xml.readElementText().trimmed() != QStringLiteral("1")) return 0;
            version = kVersion;
        }
        else {
            xml.skipCurrentElement();
        }
    }
    while (!xml.atEnd()) xml.readNext();
    return xml.hasError() || !matchedHost ? 0 : version;
}

bool ClientHdrPeak::isSafeProfileName(const QString& name)
{
    // WCS supplies a filename relative to the system color directory.
    static const QRegularExpression invalid(QStringLiteral(R"([\\/:*?"<>|\x00-\x1f])"));
    static const QRegularExpression device(
        QStringLiteral(R"(^(CON|PRN|AUX|NUL|(?:COM|LPT)[1-9\x{b9}\x{b2}\x{b3}]) *(?:\.|$))"),
        QRegularExpression::CaseInsensitiveOption);
    return !name.isEmpty() && !name.endsWith('.') && !name.endsWith(' ') &&
           !invalid.match(name).hasMatch() && !device.match(name).hasMatch();
}

std::optional<int> ClientHdrPeak::parseMhc2PeakNits(const QByteArray& icc)
{
    if (icc.size() < 132 || icc.size() > kMaxProfileBytes || icc.size() % 4 != 0 ||
        readBe32(icc, 0) != quint32(icc.size()) || icc.mid(36, 4) != "acsp" ||
        (icc[8] != 2 && icc[8] != 4) || (uchar(icc[9]) >> 4) > 9 || (icc[9] & 15) > 9 ||
        icc[10] || icc[11] || icc.mid(12, 8) != "mntrRGB " ||
        (icc.mid(20, 4) != "XYZ " && icc.mid(20, 4) != "Lab ") ||
        !validProfileDateTime(icc) || readBe32(icc, 64) > 3 ||
        !std::all_of(icc.cbegin() + 100, icc.cbegin() + 128, [](char c) { return c == 0; })) {
        return std::nullopt;
    }
    const quint32 tagCount = readBe32(icc, 128);
    if (tagCount > quint32((icc.size() - 132) / 12)) return std::nullopt;
    const quint32 tableEnd = 132 + tagCount * 12;

    std::optional<int> peak;
    for (quint32 i = 0; i < tagCount; ++i) {
        const qsizetype e = 132 + qsizetype(i) * 12;
        const quint32 offset = readBe32(icc, e + 4);
        const quint32 size = readBe32(icc, e + 8);
        if (size < 8 || offset < tableEnd || offset % 4 != 0 ||
            offset > quint32(icc.size()) || size > quint32(icc.size()) - offset) {
            return std::nullopt;
        }
        if (std::memcmp(icc.constData() + e, "MHC2", 4) != 0) continue;
        if (peak || size < 36 || icc.mid(offset, 4) != "MHC2" || readBe32(icc, offset + 4) != 0) {
            return std::nullopt;
        }

        // ICC permits sharing a whole tag payload, but a second tag must
        // never claim only part of the calibration data. Check both sides
        // of the directory without allocating a copy of the tag table.
        for (quint32 j = 0; j < tagCount; ++j) {
            const qsizetype other = 132 + qsizetype(j) * 12;
            const quint32 start = readBe32(icc, other + 4);
            const quint32 length = readBe32(icc, other + 8);
            if (start == offset && length == size) continue;
            if (start < offset + size && offset < quint64(start) + length) return std::nullopt;
        }

        // MHC2 offsets are relative to the tag. An omitted matrix means identity.
        const auto fits = [size](quint32 start, quint32 length) {
            return start >= 36 && start % 4 == 0 && start <= size && length <= size - start;
        };
        const quint32 matrix = readBe32(icc, offset + 20);
        constexpr quint32 matrixSize = 12 * 4;
        if (matrix && !fits(matrix, matrixSize)) return std::nullopt;
        const quint32 entries = readBe32(icc, offset + 8);
        if (entries < 2 || entries > 4096) return std::nullopt;
        const quint32 curveSize = 8 + entries * 4;
        quint32 curves[3] = {};
        for (int channel = 0; channel < 3; ++channel) {
            const quint32 lut = readBe32(icc, offset + 24 + channel * 4);
            if (!fits(lut, curveSize) || icc.mid(offset + lut, 4) != "sf32" ||
                readBe32(icc, offset + lut + 4) != 0) return std::nullopt;
            if (matrix && matrix < lut + curveSize && lut < matrix + matrixSize) return std::nullopt;
            // Channels may share a complete curve, but not a partial one.
            for (int j = 0; j < channel; ++j) {
                const quint32 other = curves[j];
                if (other != lut && other < lut + curveSize && lut < other + curveSize) {
                    return std::nullopt;
                }
            }
            curves[channel] = lut;
        }
        const qint32 minimum = qint32(readBe32(icc, offset + 12));
        const qint32 maximum = qint32(readBe32(icc, offset + 16));
        if (minimum < 0 || minimum >= maximum) return std::nullopt;
        peak = normalizeNits(double(maximum) / 65536.0);
        if (!peak) return std::nullopt;
    }
    return peak;
}

std::optional<int> ClientHdrPeak::parseEdidPeakNits(const QByteArray& edid)
{
    static constexpr uchar kHdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    if (edid.size() < 128 || edid.size() > kMaxEdidBytes || (edid.size() % 128) != 0) {
        return std::nullopt;
    }
    const auto* d = reinterpret_cast<const uchar*>(edid.constData());
    if (std::memcmp(d, kHdr, 8) != 0 || !validEdidChecksum(d) ||
        d[18] != 1 || d[19] > 4 || edid.size() != 128 * (1 + d[126])) return std::nullopt;

    // Check the entire EDID before trusting any one extension's metadata.
    std::optional<int> peak;
    for (int b = 1; b <= d[126]; ++b) {
        const uchar* blk = d + b * 128;
        if (!validEdidChecksum(blk) || std::all_of(blk, blk + 128, [](uchar c) { return c == 0; })) {
            return std::nullopt;
        }
        if (blk[0] != 0x02 || blk[1] < 3) continue;
        if (blk[2] == 0) {
            // No data block collection or detailed timings. Only padding may follow.
            if (!std::all_of(blk + 4, blk + 127, [](uchar c) { return c == 0; })) return std::nullopt;
            continue;
        }
        if (blk[2] < 4 || blk[2] >= 128) return std::nullopt;
        for (int off = 4; off < blk[2];) {
            if (blk[off] == 0) {
                if (!std::all_of(blk + off, blk + blk[2], [](uchar c) { return c == 0; })) return std::nullopt;
                break;
            }
            const int tag = (blk[off] >> 5) & 0x07;
            const int len = blk[off] & 0x1F;
            if (off + 1 + len > blk[2] || (tag == 7 && !len)) return std::nullopt;
            const bool hdr = tag == 7 && blk[off + 1] == 0x06;
            if (hdr && (len < 3 || len > 6)) return std::nullopt;
            if (hdr && len >= 4 &&
                (blk[off + 2] & 0x04) != 0 && (blk[off + 3] & 0x01) != 0 && blk[off + 4] != 0) {
                const auto nits = normalizeNits(50.0 * std::exp2(double(blk[off + 4]) / 32.0));
                if (peak && peak != nits) return std::nullopt;
                peak = nits;
            }
            off += 1 + len;
        }
    }
    return peak;
}

QString ClientHdrPeak::normalizeLinuxConnector(const QString& name)
{
    QString s = name.trimmed().toUpper();
    static const QRegularExpression kCard(QStringLiteral("^CARD\\d+-(.+)$"));
    if (const auto m = kCard.match(s); m.hasMatch()) s = m.captured(1);
    static const QRegularExpression kHdmiA(QStringLiteral("^HDMI-A-(\\d+)$"));
    if (const auto m = kHdmiA.match(s); m.hasMatch()) return QStringLiteral("HDMI-") + m.captured(1);
    static const QRegularExpression kDp(QStringLiteral("^DISPLAYPORT-(\\d+)$"));
    if (const auto m = kDp.match(s); m.hasMatch()) return QStringLiteral("DP-") + m.captured(1);
    return s;
}

std::optional<int> ClientHdrPeak::linuxPeakNits(const QString& name, const QDir& drmDir)
{
    const QString target = normalizeLinuxConnector(name);
    if (target.isEmpty()) return std::nullopt;
    static const QRegularExpression connector(QStringLiteral("^(card\\d+)-.+$"), QRegularExpression::CaseInsensitiveOption);
    const QString card = connector.match(name.trimmed()).captured(1);
    QString match;
    for (const QString& entry : drmDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const auto matchEntry = connector.match(entry);
        if (!matchEntry.hasMatch() || normalizeLinuxConnector(entry) != target) continue;
        if (!card.isEmpty() && matchEntry.captured(1).compare(card, Qt::CaseInsensitive) != 0) continue;

        const QString dir = drmDir.filePath(entry);
        QFile status(dir + QStringLiteral("/status"));
        if (!status.open(QIODevice::ReadOnly)) return std::nullopt;
        const QByteArray state = status.read(64).trimmed();
        if (state == "disconnected") continue;
        if (state != "connected" || !match.isEmpty()) return std::nullopt;
        match = dir;
    }
    if (match.isEmpty()) return std::nullopt;
    QFile edid(match + QStringLiteral("/edid"));
    if (!edid.open(QIODevice::ReadOnly)) return std::nullopt;
    return parseEdidPeakNits(edid.read(kMaxEdidBytes + 1));
}

bool ClientHdrPeak::matchesProbe(const QRect& screen, const QVector<QRect>& displays, int probeIndex)
{
    if (!screen.isValid() || probeIndex < 0 || probeIndex >= displays.size()) return false;
    // Qt sizes can be DPI-scaled. Session window placement uses native origins.
    if (displays[probeIndex].topLeft() != screen.topLeft()) return false;
    for (int i = 0; i < displays.size(); ++i) {
        if (!displays[i].isValid() || (i != probeIndex && displays[i].topLeft() == screen.topLeft())) {
            return false;
        }
    }
    return true;
}

ClientHdrPeak ClientHdrPeak::collect(const QScreen* screen, int probeIndex)
{
    ClientHdrPeak peak;
#if defined(Q_OS_WIN32) || defined(Q_OS_LINUX)
    if (!screen) return peak;
    const QRect geometry = screen->geometry();
    const QString screenName = screen->name();
    QVector<QRect> displays;
    const int count = SDL_GetNumVideoDisplays();
    for (int i = 0; i < count; ++i) {
        SDL_Rect bounds;
        if (SDL_GetDisplayBounds(i, &bounds) != 0) return peak;
        displays.append(QRect(bounds.x, bounds.y, bounds.w, bounds.h));
    }
    if (!matchesProbe(geometry, displays, probeIndex)) return peak;
    for (const auto* other : QGuiApplication::screens()) {
        if (other != screen && other->geometry().topLeft() == geometry.topLeft()) return peak;
    }
#else
    Q_UNUSED(screen);
    Q_UNUSED(probeIndex);
#endif

#if defined(Q_OS_WIN32)
    const QString device = findMonitorDeviceAtOrigin(geometry.topLeft());
    if (device.isEmpty() ||
        (screenName.startsWith(QStringLiteral("\\\\.\\DISPLAY"), Qt::CaseInsensitive) &&
         screenName.compare(device, Qt::CaseInsensitive) != 0)) return peak;

    constexpr UINT32 flags = QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE;
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(flags, &pathCount, &modeCount) != ERROR_SUCCESS) return peak;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(flags, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS) {
        return peak;
    }
    paths.resize(pathCount);

    const DISPLAYCONFIG_PATH_INFO* matchedPath = nullptr;
    for (const auto& path : paths) {
        if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE)) continue;
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src = {};
        src.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(src),
                      path.sourceInfo.adapterId, path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS) return peak;
        if (_wcsicmp(src.viewGdiDeviceName, reinterpret_cast<const wchar_t*>(device.utf16())) == 0) {
            if (matchedPath || !path.targetInfo.targetAvailable) return peak;
            matchedPath = &path;
        }
    }
    if (!matchedPath) return peak;

    peak.calibratedNits = readWindowsMhc2Peak(
        matchedPath->targetInfo.adapterId, matchedPath->sourceInfo.id).value_or(0);

    ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        for (UINT ai = 0;; ++ai) {
            ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(ai, &adapter))) break;
            DXGI_ADAPTER_DESC1 ad = {};
            if (!adapter || FAILED(adapter->GetDesc1(&ad)) ||
                ad.AdapterLuid.HighPart != matchedPath->sourceInfo.adapterId.HighPart ||
                ad.AdapterLuid.LowPart != matchedPath->sourceInfo.adapterId.LowPart) continue;
            bool found = false;
            for (UINT oi = 0;; ++oi) {
                ComPtr<IDXGIOutput> out;
                const HRESULT hr = adapter->EnumOutputs(oi, &out);
                if (hr == DXGI_ERROR_NOT_FOUND) break;
                if (FAILED(hr)) {
                    peak.edidNits = 0;
                    return peak;
                }
                DXGI_OUTPUT_DESC od = {};
                ComPtr<IDXGIOutput6> out6;
                DXGI_OUTPUT_DESC1 od1 = {};
                if (FAILED(out->GetDesc(&od)) || !od.AttachedToDesktop ||
                    _wcsicmp(od.DeviceName, reinterpret_cast<const wchar_t*>(device.utf16())) != 0) continue;
                if (found || od.DesktopCoordinates.left != geometry.x() ||
                    od.DesktopCoordinates.top != geometry.y()) return {};
                found = true;
                if (FAILED(out.As(&out6)) || FAILED(out6->GetDesc1(&od1))) continue;
                // The luminance and display identity must still describe the
                // same attached output if the desktop changed during the read.
                if (!od1.AttachedToDesktop || od1.Monitor != od.Monitor ||
                    _wcsicmp(od1.DeviceName, od.DeviceName) != 0 ||
                    od1.DesktopCoordinates.left != od.DesktopCoordinates.left ||
                    od1.DesktopCoordinates.top != od.DesktopCoordinates.top) return {};
                if (od1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                    peak.edidNits = normalizeNits(od1.MaxLuminance).value_or(0);
                }
            }
            break;
        }
    }
#elif defined(Q_OS_LINUX)
    peak.edidNits = linuxPeakNits(screenName, QDir(QStringLiteral("/sys/class/drm"))).value_or(0);
#endif
    return peak;
}
