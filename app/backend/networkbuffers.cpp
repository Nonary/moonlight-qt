#include "networkbuffers.h"

#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QNetworkInterface>
#include <QUdpSocket>

#ifdef Q_OS_WIN
#include <QPointer>
#include <QStringList>
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <shellapi.h>

#include <thread>
#include <vector>
#endif

namespace {

#ifdef Q_OS_WIN
// Settings that size an adapter's receive descriptor ring: the standard NDIS
// keyword, and the Realtek USB driver's ring length and in-flight USB
// transfers. A ring below 256 descriptors overflows on a PyroWave burst.
const wchar_t* const k_ReceiveKeywords[] = { L"*ReceiveBuffers", L"ReceiveBufferLen", L"PendingReceives" };
constexpr int k_MinimumReceiveDescriptors = 256;
// Raise to the driver's maximum, but not to absurd rings some drivers allow.
constexpr int k_MaximumReceiveDescriptors = 2048;
const wchar_t* const k_NetClassKey =
    L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e972-e325-11ce-bfc1-08002be10318}";

struct ReceiveSetting {
    QString adapterName;
    QString adapterDescription;
    QString keyword;
    QString displayName;
    int current = 0;
    int maximum = 0;
    int target = 0;
};

bool readRegistryInt(HKEY key, const wchar_t* subKey, const wchar_t* name, int& value)
{
    wchar_t text[64] = {};
    DWORD size = sizeof(text);
    DWORD type = 0;
    if (RegGetValueW(key, subKey, name, RRF_RT_REG_SZ | RRF_RT_REG_DWORD, &type, text, &size) != ERROR_SUCCESS) {
        return false;
    }
    if (type == REG_DWORD) {
        value = int(*reinterpret_cast<DWORD*>(text));
        return true;
    }
    bool ok = false;
    value = QString::fromWCharArray(text).trimmed().toInt(&ok);
    return ok;
}

QString readRegistryString(HKEY key, const wchar_t* subKey, const wchar_t* name)
{
    wchar_t text[256] = {};
    DWORD size = sizeof(text);
    if (RegGetValueW(key, subKey, name, RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS) {
        return {};
    }
    return QString::fromWCharArray(text);
}

// The adapter's driver key under the network class, found by its interface GUID.
HKEY openAdapterKey(const QString& interfaceGuid)
{
    HKEY classKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, k_NetClassKey, 0, KEY_READ, &classKey) != ERROR_SUCCESS) {
        return nullptr;
    }
    HKEY found = nullptr;
    for (DWORD index = 0; found == nullptr; ++index) {
        wchar_t name[64] = {};
        DWORD nameLength = ARRAYSIZE(name);
        if (RegEnumKeyExW(classKey, index, name, &nameLength, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        HKEY adapterKey = nullptr;
        if (RegOpenKeyExW(classKey, name, 0, KEY_READ, &adapterKey) != ERROR_SUCCESS) {
            continue;
        }
        if (readRegistryString(adapterKey, nullptr, L"NetCfgInstanceId").compare(interfaceGuid, Qt::CaseInsensitive) == 0) {
            found = adapterKey;
        }
        else {
            RegCloseKey(adapterKey);
        }
    }
    RegCloseKey(classKey);
    return found;
}

std::vector<ReceiveSetting> scanReceiveSettings()
{
    std::vector<ReceiveSetting> settings;
    ULONG size = 16 * 1024;
    std::vector<unsigned char> buffer;
    ULONG result = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3 && result == ERROR_BUFFER_OVERFLOW; ++attempt) {
        buffer.resize(size);
        result = GetAdaptersAddresses(AF_UNSPEC,
                                      GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST |
                                      GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                      nullptr, reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()), &size);
    }
    if (result != NO_ERROR) {
        return settings;
    }
    for (auto adapter = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()); adapter != nullptr; adapter = adapter->Next) {
        // Wired adapters in use. Wi-Fi rarely exposes these rings, and PyroWave
        // bitrates need a wired link anyway.
        if (adapter->OperStatus != IfOperStatusUp || adapter->IfType != IF_TYPE_ETHERNET_CSMACD) {
            continue;
        }
        const HKEY adapterKey = openAdapterKey(QString::fromLatin1(adapter->AdapterName));
        if (adapterKey == nullptr) {
            continue;
        }
        for (const wchar_t* keyword : k_ReceiveKeywords) {
            const std::wstring params = std::wstring(L"Ndi\\Params\\") + keyword;
            ReceiveSetting setting;
            if (!readRegistryInt(adapterKey, params.c_str(), L"max", setting.maximum)) {
                continue;
            }
            // An absent value means the driver's default is in effect.
            if (!readRegistryInt(adapterKey, nullptr, keyword, setting.current) &&
                    !readRegistryInt(adapterKey, params.c_str(), L"default", setting.current)) {
                continue;
            }
            if (setting.current >= qMin(setting.maximum, k_MinimumReceiveDescriptors)) {
                continue;
            }
            setting.adapterName = QString::fromWCharArray(adapter->FriendlyName);
            setting.adapterDescription = QString::fromWCharArray(adapter->Description);
            setting.keyword = QString::fromWCharArray(keyword);
            const QString description = readRegistryString(adapterKey, params.c_str(), L"ParamDesc");
            // Indirect "@driver.inf,..." strings need a resource lookup; the keyword reads fine.
            setting.displayName = description.isEmpty() || description.startsWith(QLatin1Char('@')) ?
                setting.keyword : description;
            setting.target = qMin(setting.maximum, k_MaximumReceiveDescriptors);
            settings.push_back(setting);
        }
        RegCloseKey(adapterKey);
    }
    return settings;
}

QString quotePowerShell(const QString& value)
{
    return QLatin1Char('\'') + QString(value).replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\'');
}

// Sets every flagged value without a restart, then restarts each adapter once.
QString windowsScript(const std::vector<ReceiveSetting>& settings)
{
    QStringList lines = { QStringLiteral("$ErrorActionPreference = 'Stop'") };
    QStringList adapters;
    for (const auto& setting : settings) {
        lines << QStringLiteral("Set-NetAdapterAdvancedProperty -InterfaceDescription %1 -RegistryKeyword %2 -RegistryValue %3 -NoRestart")
                     .arg(quotePowerShell(setting.adapterDescription), quotePowerShell(setting.keyword))
                     .arg(setting.target);
        if (!adapters.contains(setting.adapterDescription)) {
            adapters << setting.adapterDescription;
        }
    }
    for (const auto& adapter : adapters) {
        lines << QStringLiteral("Restart-NetAdapter -InterfaceDescription %1 -Confirm:$false").arg(quotePowerShell(adapter));
    }
    return lines.join(QStringLiteral("; "));
}
#endif

}

NetworkBuffers::NetworkBuffers(QObject* parent)
    : QObject(parent)
{
#ifdef Q_OS_WIN
    refresh();
#endif
}

int NetworkBuffers::wiredLinkMbps(bool* wirelessConnected)
{
    int fastest = 0;
    bool wireless = false;
#if defined(Q_OS_LINUX)
    const QDir netDir(QStringLiteral("/sys/class/net"));
    for (const QString& name : netDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString path = netDir.filePath(name);
        // Virtual interfaces (bridges, VPNs, containers) have no device
        if (!QFile::exists(path + QStringLiteral("/device"))) {
            continue;
        }
        QFile state(path + QStringLiteral("/operstate"));
        if (!state.open(QIODevice::ReadOnly) || state.readAll().trimmed() != "up") {
            continue;
        }
        if (QFile::exists(path + QStringLiteral("/wireless")) ||
                QFile::exists(path + QStringLiteral("/phy80211"))) {
            wireless = true;
            continue;
        }
        QFile speed(path + QStringLiteral("/speed"));
        if (speed.open(QIODevice::ReadOnly)) {
            bool ok = false;
            const int mbps = speed.readAll().trimmed().toInt(&ok);
            if (ok && mbps > fastest) {
                fastest = mbps;
            }
        }
    }
#elif defined(Q_OS_WIN)
    ULONG size = 16 * 1024;
    std::vector<unsigned char> buffer;
    ULONG result = ERROR_BUFFER_OVERFLOW;
    for (int attempt = 0; attempt < 3 && result == ERROR_BUFFER_OVERFLOW; ++attempt) {
        buffer.resize(size);
        result = GetAdaptersAddresses(AF_UNSPEC,
                                      GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST |
                                      GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                      nullptr, reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()), &size);
    }
    if (result == NO_ERROR) {
        for (auto adapter = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()); adapter != nullptr; adapter = adapter->Next) {
            if (adapter->OperStatus != IfOperStatusUp) {
                continue;
            }
            if (adapter->IfType == IF_TYPE_IEEE80211) {
                wireless = true;
            }
            else if (adapter->IfType == IF_TYPE_ETHERNET_CSMACD) {
                const int mbps = int(adapter->ReceiveLinkSpeed / 1000000);
                if (mbps > fastest) {
                    fastest = mbps;
                }
            }
        }
    }
#endif
    if (wirelessConnected != nullptr) {
        *wirelessConnected = wireless;
    }
    return fastest;
}

int NetworkBuffers::routedWiredLinkMbps(const QHostAddress& host)
{
    if (host.isNull()) return 0;
    QUdpSocket route;
    route.connectToHost(host, 9);
    if (!route.waitForConnected(200)) return 0;
    const QHostAddress source = route.localAddress();
    for (const auto& netInterface : QNetworkInterface::allInterfaces()) {
        if (!(netInterface.flags() & QNetworkInterface::IsUp) ||
            (netInterface.flags() & QNetworkInterface::IsLoopBack)) continue;
        bool ownsSource = false;
        for (const auto& entry : netInterface.addressEntries()) {
            if (entry.ip() == source) { ownsSource = true; break; }
        }
        if (!ownsSource) continue;
#ifdef Q_OS_LINUX
        const QString path = QStringLiteral("/sys/class/net/") + netInterface.name();
        if (!QFile::exists(path + QStringLiteral("/device")) ||
            QFile::exists(path + QStringLiteral("/wireless")) ||
            QFile::exists(path + QStringLiteral("/phy80211"))) return 0;
        QFile duplex(path + QStringLiteral("/duplex"));
        if (!duplex.open(QIODevice::ReadOnly) || duplex.readAll().trimmed() != "full") return 0;
        QFile speed(path + QStringLiteral("/speed"));
        if (!speed.open(QIODevice::ReadOnly)) return 0;
        bool valid = false;
        const int mbps = speed.readAll().trimmed().toInt(&valid);
        return valid && mbps > 0 ? mbps : 0;
#elif defined(Q_OS_WIN)
        ULONG size = 16 * 1024;
        std::vector<unsigned char> buffer;
        ULONG result = ERROR_BUFFER_OVERFLOW;
        for (int attempt = 0; attempt < 3 && result == ERROR_BUFFER_OVERFLOW; ++attempt) {
            buffer.resize(size);
            result = GetAdaptersAddresses(AF_UNSPEC,
                                          GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST |
                                          GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                          nullptr, reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()), &size);
        }
        if (result != NO_ERROR) return 0;
        for (auto adapter = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()); adapter; adapter = adapter->Next) {
            if (adapter->OperStatus == IfOperStatusUp && adapter->IfType == IF_TYPE_ETHERNET_CSMACD &&
                (adapter->IfIndex == ULONG(netInterface.index()) || adapter->Ipv6IfIndex == ULONG(netInterface.index()))) {
                return int(adapter->ReceiveLinkSpeed / 1'000'000);
            }
        }
#endif
        return 0;
    }
    return 0;
}

#ifdef Q_OS_WIN
QString NetworkBuffers::launchWarning()
{
    if (scanReceiveSettings().empty()) {
        return {};
    }
    return tr("This PC's network adapter has a small receive buffer, so PyroWave frames may lose detail. Fix it in Settings, below the video codec.");
}
#endif

QString NetworkBuffers::fixDescription() const
{
    return tr("Raises the adapter's receive buffers to its maximum and restarts it, which briefly drops the network. Asks for administrator permission.");
}

void NetworkBuffers::refresh()
{
#ifdef Q_OS_WIN
    const auto settings = scanReceiveSettings();
    m_NeedsFix = !settings.empty();
    m_WindowsScript = windowsScript(settings);
    QStringList details;
    QString adapter;
    for (const auto& setting : settings) {
        adapter = setting.adapterName;
        details << tr("%1 %2 of %3").arg(setting.displayName).arg(setting.current).arg(setting.maximum);
    }
    m_ProblemText = m_NeedsFix ?
        tr("The network adapter \"%1\" has a small receive buffer (%2). PyroWave bursts overflow it, so frames lose detail and still images shimmer.")
            .arg(adapter, details.join(QStringLiteral(", "))) :
        QString();
    emit changed();
#endif
}

void NetworkBuffers::apply()
{
#ifdef Q_OS_WIN
    if (m_Busy || !m_NeedsFix) {
        return;
    }

    m_Busy = true;
    m_Message = tr("Waiting for authorization…");
    emit changed();

    // UAC and the adapter restart block, so run them off the UI thread.
    const QString script = m_WindowsScript;
    QPointer<NetworkBuffers> self(this);
    std::thread([self, script]() {
        const QByteArray encoded = QByteArray(reinterpret_cast<const char*>(script.utf16()),
                                              script.size() * 2).toBase64();
        const std::wstring parameters =
            L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -EncodedCommand " +
            QString::fromLatin1(encoded).toStdWString();
        SHELLEXECUTEINFOW info = {};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        info.lpVerb = L"runas";
        info.lpFile = L"powershell.exe";
        info.lpParameters = parameters.c_str();
        info.nShow = SW_HIDE;
        const bool started = ShellExecuteExW(&info) && info.hProcess != nullptr;
        const bool cancelled = !started && GetLastError() == ERROR_CANCELLED;
        DWORD exitCode = 1;
        if (started) {
            WaitForSingleObject(info.hProcess, 120000);
            GetExitCodeProcess(info.hProcess, &exitCode);
            CloseHandle(info.hProcess);
        }
        QMetaObject::invokeMethod(qApp, [self, started, cancelled, exitCode]() {
            if (self) {
                self->finishApply(started, cancelled, exitCode);
            }
        }, Qt::QueuedConnection);
    }).detach();
#endif
}

#ifdef Q_OS_WIN
void NetworkBuffers::finishApply(bool started, bool cancelled, unsigned long exitCode)
{
    m_Busy = false;
    refresh();
    if (started && exitCode == 0 && !m_NeedsFix) {
        m_Message = tr("Receive buffers raised. The adapter restarted; reconnect any running stream.");
    }
    else if (cancelled) {
        m_Message = tr("Authorization was cancelled.");
    }
    else {
        m_Message = tr("The change failed (exit code %1). Run the command below instead.").arg(exitCode);
    }
    emit changed();
}
#endif

void NetworkBuffers::copyCommand()
{
#ifdef Q_OS_WIN
    QGuiApplication::clipboard()->setText(m_WindowsScript);
    m_Message = tr("Command copied. Paste it into PowerShell opened as administrator.");
    emit changed();
#endif
}
