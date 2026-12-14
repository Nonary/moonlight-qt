#include "clienthdrpeak.h"

#include <QFile>
#include <QRegularExpression>
#include <QScreen>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#if defined(Q_OS_LINUX)
#include <QDir>
#elif defined(Q_OS_WIN32)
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
    const auto* p = reinterpret_cast<const uchar*>(bytes.constData() + offset);
    return (quint32(p[0]) << 24) | (quint32(p[1]) << 16) | (quint32(p[2]) << 8) | quint32(p[3]);
}

bool validEdidChecksum(const uchar* block)
{
    uchar sum = 0;
    for (int i = 0; i < 128; ++i) sum = uchar(sum + block[i]);
    return sum == 0;
}

#ifdef Q_OS_WIN32
using Microsoft::WRL::ComPtr;

bool isSafeBasename(const QString& name)
{
    return !name.isEmpty() && name != "." && name != ".." &&
           !name.endsWith('.') && !name.endsWith(' ') &&
           !name.contains(QChar('\0')) && !name.contains('/') &&
           !name.contains('\\') && !name.contains(':');
}

QString findMonitorDeviceAtOrigin(const QPoint& origin)
{
    struct Search { QPoint origin; QString device; bool ambiguous = false; } s{origin, {}, false};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR mon, HDC, LPRECT, LPARAM data) -> BOOL {
        auto* s = reinterpret_cast<Search*>(data);
        MONITORINFOEXW mi = {};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi) &&
            mi.rcMonitor.left == s->origin.x() && mi.rcMonitor.top == s->origin.y()) {
            if (!s->device.isEmpty()) { s->ambiguous = true; return FALSE; }
            s->device = QString::fromWCharArray(mi.szDevice);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&s));
    return s.ambiguous ? QString() : s.device;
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
    if (!getScope || !getDefault || FAILED(getScope(targetAdapter, sourceId, &scope)) ||
        FAILED(getDefault(scope, targetAdapter, sourceId, CPT_ICC, CPST_EXTENDED_DISPLAY_COLOR_MODE, &rawName)) ||
        !rawName) {
        if (rawName) LocalFree(rawName);
        freeLib();
        return std::nullopt;
    }

    const QString profileName = QString::fromWCharArray(rawName);
    LocalFree(rawName);
    if (!isSafeBasename(profileName)) { freeLib(); return std::nullopt; }

    wchar_t dirBuf[MAX_PATH] = {};
    DWORD dirSize = MAX_PATH;
    QString colorDir;
    if (getDir && getDir(nullptr, dirBuf, &dirSize)) {
        colorDir = QString::fromWCharArray(dirBuf);
    } else if (const UINT n = GetSystemWindowsDirectoryW(dirBuf, MAX_PATH); n > 0 && n < MAX_PATH) {
        colorDir = QString::fromWCharArray(dirBuf, int(n)) + QStringLiteral("\\System32\\spool\\drivers\\color");
    }
    freeLib();
    if (colorDir.isEmpty()) return std::nullopt;

    const QString fullPath = colorDir + QLatin1Char('\\') + profileName;
    const DWORD attrs = GetFileAttributesW(reinterpret_cast<const wchar_t*>(fullPath.utf16()));
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        return std::nullopt;
    }

    QFile file(fullPath);
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxProfileBytes) return std::nullopt;
    return ClientHdrPeak::parseMhc2PeakNits(file.read(kMaxProfileBytes + 1));
}
#endif

}

std::optional<int> ClientHdrPeak::parseMhc2PeakNits(const QByteArray& icc)
{
    if (icc.size() < 132 || icc.size() > kMaxProfileBytes ||
        readBe32(icc, 0) != quint32(icc.size()) || icc.mid(36, 4) != "acsp") {
        return std::nullopt;
    }
    const quint32 tagCount = readBe32(icc, 128);
    if (tagCount > quint32((icc.size() - 132) / 12)) return std::nullopt;
    const quint32 tableEnd = 132 + tagCount * 12;

    for (quint32 i = 0; i < tagCount; ++i) {
        const qsizetype e = 132 + qsizetype(i) * 12;
        if (icc.mid(e, 4) != "MHC2") continue;
        const quint32 offset = readBe32(icc, e + 4);
        const quint32 size = readBe32(icc, e + 8);
        if (size < 36 || offset < tableEnd || offset % 4 != 0 ||
            offset > quint32(icc.size()) || size > quint32(icc.size()) - offset ||
            icc.mid(qsizetype(offset), 4) != "MHC2") {
            return std::nullopt;
        }
        return normalizeNits(double(qint32(readBe32(icc, qsizetype(offset) + 16))) / 65536.0);
    }
    return std::nullopt;
}

std::optional<int> ClientHdrPeak::parseEdidPeakNits(const QByteArray& edid)
{
    static constexpr uchar kHdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    if (edid.size() < 128 || edid.size() > kMaxEdidBytes || (edid.size() % 128) != 0) {
        return std::nullopt;
    }
    const auto* d = reinterpret_cast<const uchar*>(edid.constData());
    if (std::memcmp(d, kHdr, 8) != 0 || !validEdidChecksum(d)) return std::nullopt;

    const qsizetype extCount = std::min<qsizetype>((edid.size() / 128) - 1, d[126]);
    for (qsizetype b = 1; b <= extCount; ++b) {
        const uchar* blk = d + b * 128;
        if (!validEdidChecksum(blk) || blk[0] != 0x02 || blk[1] < 3 || blk[2] < 4 || blk[2] >= 128) {
            continue;
        }
        for (int off = 4; off < blk[2];) {
            const int tag = (blk[off] >> 5) & 0x07;
            const int len = blk[off] & 0x1F;
            if (off + 1 + len > blk[2]) break;
            if (tag == 7 && len >= 4 && blk[off + 1] == 0x06 &&
                (blk[off + 2] & 0x04) != 0 && (blk[off + 3] & 0x01) != 0 && blk[off + 4] != 0) {
                if (const auto nits = normalizeNits(50.0 * std::exp2(double(blk[off + 4]) / 32.0))) {
                    return nits;
                }
            }
            off += 1 + len;
        }
    }
    return std::nullopt;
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

ClientHdrPeak ClientHdrPeak::collect(const QScreen* screen)
{
    ClientHdrPeak peak;
    if (!screen) return peak;

#if defined(Q_OS_WIN32)
    const QString device = findMonitorDeviceAtOrigin(screen->geometry().topLeft());
    if (device.isEmpty()) return peak;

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
        if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) || !path.targetInfo.targetAvailable) continue;
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src = {};
        src.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(src),
                      path.sourceInfo.adapterId, path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&src.header) == ERROR_SUCCESS &&
            _wcsicmp(src.viewGdiDeviceName, reinterpret_cast<const wchar_t*>(device.utf16())) == 0) {
            if (matchedPath) return peak;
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
            if (factory->EnumAdapters1(ai, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 ad = {};
            if (!adapter || FAILED(adapter->GetDesc1(&ad)) ||
                ad.AdapterLuid.HighPart != matchedPath->sourceInfo.adapterId.HighPart ||
                ad.AdapterLuid.LowPart != matchedPath->sourceInfo.adapterId.LowPart) continue;
            for (UINT oi = 0;; ++oi) {
                ComPtr<IDXGIOutput> out;
                if (adapter->EnumOutputs(oi, &out) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC od = {};
                ComPtr<IDXGIOutput6> out6;
                DXGI_OUTPUT_DESC1 od1 = {};
                if (out && SUCCEEDED(out->GetDesc(&od)) && od.AttachedToDesktop &&
                    _wcsicmp(od.DeviceName, reinterpret_cast<const wchar_t*>(device.utf16())) == 0 &&
                    SUCCEEDED(out.As(&out6)) && SUCCEEDED(out6->GetDesc1(&od1)) &&
                    od1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
                    peak.edidNits = normalizeNits(od1.MaxLuminance).value_or(0);
                    return peak;
                }
            }
        }
    }
#elif defined(Q_OS_LINUX)
    const QDir drmDir(QStringLiteral("/sys/class/drm"));
    const QString target = normalizeLinuxConnector(screen->name());
    QStringList matched, matchedEnabled, allConnected, allEnabled;
    static const QRegularExpression kConn(QStringLiteral("^card\\d+-.+$"));
    auto readLine = [](const QString& p) {
        QFile f(p);
        return f.open(QIODevice::ReadOnly | QIODevice::Text) ? QString::fromUtf8(f.read(64)).trimmed() : QString();
    };
    for (const QString& entry : drmDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (!kConn.match(entry).hasMatch()) continue;
        const QString dir = drmDir.filePath(entry);
        if (readLine(dir + QStringLiteral("/status")).compare(QStringLiteral("connected"), Qt::CaseInsensitive) != 0) {
            continue;
        }
        const bool enabled = readLine(dir + QStringLiteral("/enabled")).compare(QStringLiteral("enabled"), Qt::CaseInsensitive) == 0;
        allConnected << dir;
        if (enabled) allEnabled << dir;
        if (!target.isEmpty() && normalizeLinuxConnector(entry) == target) {
            matched << dir;
            if (enabled) matchedEnabled << dir;
        }
    }
    const QString chosen =
        matched.size() == 1 ? matched.first() :
        matched.size() > 1 ? (matchedEnabled.size() == 1 ? matchedEnabled.first() : QString()) :
        allEnabled.size() == 1 ? allEnabled.first() :
        (allEnabled.isEmpty() && allConnected.size() == 1 ? allConnected.first() : QString());
    if (!chosen.isEmpty()) {
        QFile edidFile(chosen + QStringLiteral("/edid"));
        if (edidFile.open(QIODevice::ReadOnly)) {
            const QByteArray bytes = edidFile.read(kMaxEdidBytes + 1);
            if (bytes.size() <= kMaxEdidBytes) {
                peak.edidNits = parseEdidPeakNits(bytes).value_or(0);
            }
        }
    }
#endif
    return peak;
}
