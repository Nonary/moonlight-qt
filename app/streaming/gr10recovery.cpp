#include "gr10recovery.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <cstring>
#include <cstdint>
#include <chrono>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
#include <sys/file.h>
#include <unistd.h>

namespace {
struct Dock { QString path, serial; int bus = 0, address = 0; };
struct Display { QByteArray identity; int capable = -1; bool enabled = false; };
// The runtime directory is shared by the Flatpak and native client. flock is
// kernel-managed, so PID namespaces cannot make an active lock appear stale.
class RecoveryLock {
public:
    explicit RecoveryLock(const QString& path) {
        fd = ::open(QFile::encodeName(path).constData(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (fd >= 0 && ::flock(fd, LOCK_EX | LOCK_NB) < 0) { ::close(fd); fd = -1; }
    }
    ~RecoveryLock() { if (fd >= 0) ::close(fd); }
    bool acquired() const { return fd >= 0; }
private:
    int fd = -1;
};
QByteArray read(const QString& path) { QFile f(path); return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray(); }
QByteArray readBytes(const QString& path) { QFile f(path); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }
QString usbNode(const Gr10Recovery::Hooks& h, const Dock& d) {
    return h.devRoot + QStringLiteral("/bus/usb/%1/%2").arg(d.bus, 3, 10, QLatin1Char('0')).arg(d.address, 3, 10, QLatin1Char('0'));
}
bool sameDock(const Dock& a, const Dock& b) { return a.path == b.path && a.serial == b.serial && a.bus == b.bus && a.address == b.address; }

bool findDock(const Gr10Recovery::Hooks& h, Dock& out) {
    QDir usb(h.sysRoot + "/bus/usb/devices"); QStringList matches;
    for (const auto& n : usb.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString p = usb.filePath(n);
        if (read(p + "/idVendor") == "04a5" && read(p + "/idProduct") == "b103") matches << n;
    }
    if (matches.size() != 1) return false;
    const QString n = matches.first(), p = usb.filePath(n);
    static const QRegularExpression route(QStringLiteral("^(\\d+)-(\\d+)(?:\\.(\\d+))?$"));
    auto match = route.match(n);
    if (!match.hasMatch()) return false;
    // A directly attached controller is unambiguous. For the known GR10 USB2
    // hub, the integrated PD controller is on its fixed port 5. Do not accept
    // arbitrary external hubs or deeper chains as evidence of the display route.
    if (!match.captured(3).isEmpty()) {
        const QString hub = usb.filePath(match.captured(1) + "-" + match.captured(2));
        if (match.captured(3) != "5" || read(hub + "/idVendor") != "04a5" || read(hub + "/idProduct") != "b105") return false;
    }
    bool ok1 = false, ok2 = false;
    const int bus = read(p + "/busnum").toInt(&ok1), address = read(p + "/devnum").toInt(&ok2);
    if (!ok1 || !ok2 || bus != match.captured(1).toInt() || bus < 1 || bus > 999 || address < 1 || address > 999) return false;
    out = {n, QString::fromLatin1(read(p + "/serial")), bus, address}; return true;
}

bool parseEdid(const QByteArray& edid, Display& display) {
    static const QByteArray header = QByteArray::fromHex("00ffffffffffff00");
    if (edid.size() < 128 || edid.left(8) != header || edid.size() != 128 * (quint8(edid[126]) + 1)) return false;
    for (int i = 0; i < edid.size(); i += 128) {
        unsigned sum = 0; for (int j = 0; j < 128; ++j) sum += quint8(edid[i + j]);
        if (sum % 256) return false;
    }
    QByteArray identity = edid.mid(8, 8);
    for (int i = 54; i < 126; i += 18) {
        const QByteArray d = edid.mid(i, 18);
        if (d.left(4) == QByteArray::fromHex("000000fc") || d.left(4) == QByteArray::fromHex("000000ff")) identity += d;
    }
    display.identity = QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex();
    return true;
}

// Stable libdrm public ABI, dynamically loaded so AppImage builds that disable
// libdrm rendering do not gain a link-time dependency.
struct ObjectProperties { uint32_t count; uint32_t* ids; uint64_t* values; };
struct Property { uint32_t id, flags; char name[32]; };
int drmCapability(const QString& card, unsigned id) {
    QLibrary lib(QStringLiteral("drm"), 2);
    using GetProps = ObjectProperties* (*)(int, uint32_t, uint32_t);
    using FreeProps = void (*)(ObjectProperties*);
    using GetProp = Property* (*)(int, uint32_t);
    using FreeProp = void (*)(Property*);
    auto get = reinterpret_cast<GetProps>(lib.resolve("drmModeObjectGetProperties"));
    auto free = reinterpret_cast<FreeProps>(lib.resolve("drmModeFreeObjectProperties"));
    auto getProp = reinterpret_cast<GetProp>(lib.resolve("drmModeGetProperty"));
    auto freeProp = reinterpret_cast<FreeProp>(lib.resolve("drmModeFreeProperty"));
    if (!get || !free || !getProp || !freeProp) return -1;
    int fd = ::open(QFile::encodeName(card).constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    int result = -1;
    if (auto props = get(fd, id, 0xc0c0c0c0)) {
        for (uint32_t i = 0; i < props->count; ++i) {
            if (auto prop = getProp(fd, props->ids[i])) {
                if (QByteArray(prop->name, strnlen(prop->name, sizeof(prop->name))) == "vrr_capable" && props->values[i] <= 1) result = int(props->values[i]);
                freeProp(prop);
            }
        }
        free(props);
    }
    ::close(fd); return result;
}

bool findDisplay(const Gr10Recovery::Hooks& h, Display& out, bool requireEnabled = true) {
    const QString dmi = h.sysRoot + "/class/dmi/id/";
    auto product = read(dmi + "product_name");
    if (read(dmi + "sys_vendor") != "Valve" || (product != "Jupiter" && product != "Galileo")) return false;
    QDir drm(h.sysRoot + "/class/drm"); QStringList connected;
    static const QRegularExpression internal(QStringLiteral("^card\\d+-(eDP|LVDS|DSI)-\\d+$"));
    static const QRegularExpression writeback(QStringLiteral("^card\\d+-Writeback-\\d+$"), QRegularExpression::CaseInsensitiveOption);
    for (const auto& n : drm.entryList({"card*-*"}, QDir::Dirs)) {
        if (internal.match(n).hasMatch() || writeback.match(n).hasMatch()) continue;
        auto status = read(drm.filePath(n + "/status"));
        if (status != "connected" && status != "disconnected") return false;
        if (status == "connected") connected << n;
    }
    if (connected != QStringList{QStringLiteral("card0-DP-1")}) return false;
    const QString connector = drm.filePath(connected.first());
    const auto enabled = read(connector + "/enabled");
    if (enabled != "enabled" && enabled != "disabled") return false;
    if (requireEnabled && enabled != "enabled") return false;
    Display result; result.enabled = enabled == "enabled";
    if (!parseEdid(readBytes(connector + "/edid"), result)) return false;
    bool ok = false; unsigned id = read(connector + "/connector_id").toUInt(&ok);
    if (!ok) return false;
    result.capable = h.capability(h.devRoot + "/dri/card0", id);
    out = result; return true;
}

int usbReset(const QString& node, int, int, const std::function<bool()>& stillSafe) {
    const int fd = ::open(QFile::encodeName(node).constData(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1000; // unavailable or access denied
    auto transfer = [fd](unsigned char type, unsigned char request, unsigned short value, void* data, unsigned short size) {
        usbdevfs_ctrltransfer ctrl{}; ctrl.bRequestType = type; ctrl.bRequest = request; ctrl.wValue = value;
        ctrl.wIndex = 0; ctrl.wLength = size; ctrl.timeout = 1000; ctrl.data = data;
        return ::ioctl(fd, USBDEVFS_CONTROL, &ctrl);
    };
    unsigned char firmware[4]{}, project = 0, runtime = 0;
    if (transfer(0xc0, 0xe2, 1, firmware, 4) != 4 ||
        transfer(0xc0, 0xe0, 0x1801, &project, 1) != 1 ||
        transfer(0xc0, 0xe0, 0xf701, &runtime, 1) != 1 ||
        firmware[0] != 0x0c || (project & 0xf0) != 0xa0 || !(runtime & 0x80)) {
        ::close(fd); return -1001;
    }
    if (!stillSafe()) { ::close(fd); return -1002; }
    // The controller often disappears before acknowledging the request.
    int result = transfer(0x40, 0xb0, 0, nullptr, 0);
    ::close(fd); return result;
}

QString ethernetDefault(const Gr10Recovery::Hooks& h) {
    QFile routes(QStringLiteral("/proc/net/route"));
    if (!routes.open(QIODevice::ReadOnly)) return {};
    QString best; unsigned bestMetric = ~0u;
    while (!routes.atEnd()) {
        const auto fields = QString::fromLatin1(routes.readLine()).simplified().split(' ');
        if (fields.size() < 8 || fields[1] != "00000000") continue;
        bool ok = false, flagsOk = false;
        unsigned metric = fields[6].toUInt(&ok), flags = fields[3].toUInt(&flagsOk, 16);
        if (!ok || !flagsOk || !(flags & 1) || metric >= bestMetric) continue;
        bestMetric = metric; best = fields[0];
    }
    if (best.isEmpty()) return {};
    return QFileInfo(h.sysRoot + "/class/net/" + best + "/device").canonicalFilePath().contains("/usb") ? best : QString();
}

bool saveState(const QString& path, const QJsonObject& state) {
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    const auto data = QJsonDocument(state).toJson(QJsonDocument::Compact);
    return f.write(data) == data.size() && f.commit();
}

bool pauseFor(int ms, const std::atomic_bool& cancelled, const Gr10Recovery::Hooks& h) {
    const qint64 end = h.nowMs() + ms;
    while (!cancelled.load()) {
        qint64 left = end - h.nowMs(); if (left <= 0) return true;
        h.sleepMs(int(std::min<qint64>(left, 100)));
    }
    return false;
}
} // namespace

int Gr10Recovery::deviceAccess() {
    Hooks h; Dock d;
    if (!findDock(h, d)) return -1;
    int fd = ::open(QFile::encodeName(usbNode(h, d)).constData(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;
    ::close(fd); return 1;
}

QString Gr10Recovery::run(const std::atomic_bool& cancelled, Hooks h) {
    if (!h.capability) h.capability = drmCapability;
    if (!h.reset) h.reset = usbReset;
    if (!h.ethernet) h.ethernet = [&h]() { return ethernetDefault(h); };
    if (!h.nowMs) h.nowMs = []() {
        return qint64(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    };
    if (!h.sleepMs) h.sleepMs = [](int ms) { QThread::msleep(unsigned(ms)); };
    if (h.stateDir.isEmpty()) {
        const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (runtime.isEmpty()) return "skipped state-unavailable";
        h.stateDir = runtime + "/moonlight-gr10-vrr";
    }
    if (h.stateDir.isEmpty() || !QDir().mkpath(h.stateDir)) return "skipped state-unavailable";
    RecoveryLock lock(h.stateDir + "/recovery.lock");
    if (!lock.acquired()) return "skipped recovery-in-progress";
    if (cancelled.load()) return "skipped cancelled";
    Dock dock; Display display;
    if (!findDock(h, dock)) return "skipped unsupported-or-ambiguous-dock";
    if (!findDisplay(h, display)) return "skipped unsupported-or-ambiguous-display";
    if (display.capable < 0) return "skipped connector-vrr-capability-unavailable";
    const QString statePath = h.stateDir + "/attempt.json";
    const auto document = QJsonDocument::fromJson(readBytes(statePath));
    if (QFileInfo::exists(statePath) && (!document.isObject() ||
        !document.object().value("attachment").isString() ||
        !document.object().value("address").isDouble())) return "skipped state-unavailable";
    QJsonObject state = document.isObject() ? document.object() : QJsonObject();
    const QString key = dock.path + "|" + dock.serial + "|" + QString::fromLatin1(display.identity);
    if (state.value("attachment").toString() != key) {
        const auto last = state.value("last_attempt_ms"); state = {}; state["attachment"] = key; state["address"] = dock.address;
        if (!last.isUndefined()) state["last_attempt_ms"] = last;
    } else if (state.value("address").toInt() != dock.address) {
        if (!state.value("resetting").toBool()) state["attempted"] = false;
        state["address"] = dock.address; state["resetting"] = false;
    }
    if (display.capable == 1) {
        state["capable"] = true; state["attempted"] = false; state["resetting"] = false;
        return saveState(statePath, state) ? "healthy" : "skipped state-unavailable";
    }
    if (state.value("attempted").toBool()) return "skipped already-attempted";
    qint64 last = qint64(state.value("last_attempt_ms").toDouble());
    if (last && h.nowMs() - last < 60000) return "skipped cooldown";
    if (!pauseFor(600, cancelled, h)) return "skipped cancelled";
    Dock currentDock; Display currentDisplay;
    if (!findDock(h, currentDock) || !sameDock(dock, currentDock) || !findDisplay(h, currentDisplay) ||
        currentDisplay.identity != display.identity || currentDisplay.capable != 0) return "skipped attachment-changed";
    const QString network = h.ethernet();
    state["attempted"] = true; state["resetting"] = true; state["last_attempt_ms"] = double(h.nowMs());
    if (!saveState(statePath, state)) return "skipped state-unavailable";
    const int result = h.reset(usbNode(h, dock), dock.bus, dock.address, [&]() {
        Dock check; Display screen;
        return !cancelled.load() && findDock(h, check) && sameDock(dock, check) && findDisplay(h, screen) &&
               screen.identity == display.identity && screen.capable == 0;
    });
    if (result <= -1000) {
        state["attempted"] = false; state["resetting"] = false; state["last_attempt_ms"] = double(last); saveState(statePath, state);
        if (result == -1000) return "skipped usb-access-denied";
        if (result == -1001) return "skipped unrecognized-controller";
        return "skipped cancelled-or-attachment-changed";
    }
    bool sawReplug = false, sawDeparture = false, restored = false;
    const qint64 deadline = h.nowMs() + 30000;
    while (h.nowMs() < deadline && pauseFor(500, cancelled, h)) {
        Dock now; Display screen;
        restored = false;
        if (!findDock(h, now)) { sawDeparture = true; continue; }
        if (now.path != dock.path || now.serial != dock.serial || now.bus != dock.bus) return "failed dock-changed";
        if (!sawReplug) {
            if (now.address == dock.address) continue;
            sawReplug = true; state["address"] = now.address; state["resetting"] = false;
            if (!saveState(statePath, state)) return "failed state-unavailable";
        } else if (now.address != state.value("address").toInt()) return "failed dock-changed";
        if (!findDisplay(h, screen, false)) continue;
        if (screen.identity != display.identity) return "failed display-changed";
        restored = screen.enabled && screen.capable == 1;
        if (restored && (network.isEmpty() || h.ethernet() == network)) {
            state["attempted"] = false; state["capable"] = true; state["resetting"] = false; saveState(statePath, state);
            return "restored network-ready";
        }
    }
    if (cancelled.load()) return "skipped cancelled";
    if (restored) {
        state["attempted"] = false; state["capable"] = true; state["resetting"] = false; saveState(statePath, state);
        return "restored network-unavailable";
    }
    if (!sawReplug && !sawDeparture) { state["resetting"] = false; saveState(statePath, state); }
    return sawReplug ? "failed capability-unavailable" : "failed dock-did-not-reenumerate";
}
