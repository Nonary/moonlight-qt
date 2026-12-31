#include <QtTest>
#include <QFile>
#include <QDir>
#include <QTemporaryDir>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include "../../app/streaming/gr10recovery.h"

class TestGr10 : public QObject {
    Q_OBJECT
    QTemporaryDir temp;
    Gr10Recovery::Hooks h;
    std::atomic_bool cancelled{false};
    qint64 clock = 100000;
    int capability = 0, resets = 0;
    bool reconnect = true, verifySafety = true;
    QString network;
    QString path(const QString& p) { return temp.path() + p; }
    void put(const QString& p, const QByteArray& data) {
        QFileInfo info(path(p)); QDir().mkpath(info.path()); QFile f(info.filePath()); QVERIFY(f.open(QIODevice::WriteOnly)); QCOMPARE(f.write(data), qint64(data.size()));
    }
    QByteArray edid(bool vrr, int model = 37) {
        QByteArray bytes(vrr ? 256 : 128, '\0');
        bytes.replace(0, 8, QByteArray::fromHex("00ffffffffffff00"));
        bytes[8] = 0x1e; bytes[9] = 0x6d; bytes[10] = char(model); bytes[12] = 1; bytes[126] = vrr ? 1 : 0;
        auto checksum = [&](int start) { unsigned sum = 0; for (int i = 0; i < 127; ++i) sum += quint8(bytes[start+i]); bytes[start+127] = char(0u - sum); };
        checksum(0);
        if (vrr) { bytes[128] = 2; bytes[129] = 3; bytes[130] = 15; bytes[132] = char(0x6a); bytes.replace(133, 10, QByteArray::fromHex("d85dc401000000002878")); checksum(128); }
        return bytes;
    }
    void display(bool vrr, int model = 37) { put("/sys/class/drm/card0-DP-1/edid", edid(vrr, model)); }
    void attach(int address) { put("/sys/bus/usb/devices/1-1.5/devnum", QByteArray::number(address)); }
private slots:
    void init() {
        QVERIFY(temp.isValid());
        QDir(temp.path()).removeRecursively(); QVERIFY(QDir().mkpath(temp.path()));
        cancelled = false; clock = 100000; capability = 0; resets = 0; reconnect = true; verifySafety = true; network.clear();
        put("/sys/class/dmi/id/sys_vendor", "Valve"); put("/sys/class/dmi/id/product_name", "Galileo");
        put("/sys/class/drm/card0-eDP-1/status", "connected");
        put("/sys/class/drm/card0-Writeback-1/status", "unknown"); put("/sys/class/drm/card0-Writeback-1/enabled", "disabled");
        put("/sys/class/drm/card0-DP-1/status", "connected"); put("/sys/class/drm/card0-DP-1/enabled", "enabled"); put("/sys/class/drm/card0-DP-1/connector_id", "154"); display(true);
        put("/sys/bus/usb/devices/1-1/idVendor", "04a5"); put("/sys/bus/usb/devices/1-1/idProduct", "b105");
        put("/sys/bus/usb/devices/1-1.5/idVendor", "04a5"); put("/sys/bus/usb/devices/1-1.5/idProduct", "b103"); put("/sys/bus/usb/devices/1-1.5/busnum", "1"); put("/sys/bus/usb/devices/1-1.5/serial", "dock"); attach(2);
        h = {}; h.sysRoot = path("/sys"); h.devRoot = path("/dev"); h.stateDir = path("/state");
        h.capability = [this](const QString&, unsigned) { return capability; };
        h.nowMs = [this]() { return clock; }; h.sleepMs = [this](int m) { clock += m; };
        h.ethernet = [this]() { return network; };
        h.reset = [this](const QString&, int, int, const std::function<bool()>& safe) {
            if (verifySafety && !safe()) return -1002;
            ++resets; if (reconnect) { attach(3); capability = 1; } return -1;
        };
    }
    void healthyRecordsCapability() { capability = 1; QCOMPARE(Gr10Recovery::run(cancelled,h), QString("healthy")); QCOMPARE(resets,0); }
    void restoresVrrOnObservedDeckTopology() { QCOMPARE(Gr10Recovery::run(cancelled,h), QString("restored network-ready")); QCOMPARE(resets,1); }
    void rejectsOtherTopologyAndDisplay() {
        put("/sys/bus/usb/devices/1-1/idProduct", "ffff"); QCOMPARE(Gr10Recovery::run(cancelled,h), QString("skipped unsupported-or-ambiguous-dock"));
        put("/sys/bus/usb/devices/1-1/idProduct", "b105"); put("/sys/class/drm/card0-HDMI-A-1/status", "connected"); QCOMPARE(Gr10Recovery::run(cancelled,h), QString("skipped unsupported-or-ambiguous-display")); QCOMPARE(resets,0);
    }
    void firstLaunchCanRecoverLostEdidAdvertisement() {
        display(false); QCOMPARE(Gr10Recovery::run(cancelled,h), QString("restored network-ready")); QCOMPARE(resets,1);
    }
    void preventsRepeatedFailedReset() {
        reconnect = false; QCOMPARE(Gr10Recovery::run(cancelled,h), QString("failed dock-did-not-reenumerate"));
        clock += 70000; QCOMPARE(Gr10Recovery::run(cancelled,h), QString("skipped already-attempted")); QCOMPARE(resets,1);
    }
    void cancellationAndAccessFailure() {
        cancelled = true; QCOMPARE(Gr10Recovery::run(cancelled,h), QString("skipped cancelled")); cancelled = false;
        h.reset = [](const QString&, int, int, const std::function<bool()>&) { return -1000; };
        QCOMPARE(Gr10Recovery::run(cancelled,h), QString("skipped usb-access-denied"));
        h.reset = [this](const QString&, int, int, const std::function<bool()>& safe) { if (!safe()) return -1002; ++resets; attach(3); capability=1; return -1; };
        QCOMPARE(Gr10Recovery::run(cancelled,h), QString("restored network-ready"));
    }
    void doesNotConfirmDifferentDisplay() {
        h.reset = [this](const QString&, int, int, const std::function<bool()>& safe) { if (!safe()) return -1002; ++resets; attach(3); display(true, 38); capability=1; return -1; };
        QCOMPARE(Gr10Recovery::run(cancelled,h), QString("failed display-changed"));
    }
    void handlesDelayedNetworkReturn() {
        int reads = 0; h.ethernet = [&]() { ++reads; return reads == 2 ? QString() : QString("eth0"); };
        QCOMPARE(Gr10Recovery::run(cancelled,h), QString("restored network-ready")); QVERIFY(reads >= 3);
    }
    void concurrentClientCannotReset() {
        QVERIFY(QDir().mkpath(h.stateDir));
        int fd = ::open(QFile::encodeName(h.stateDir + "/recovery.lock").constData(), O_CREAT | O_RDWR, 0600);
        QVERIFY(fd >= 0); QCOMPARE(::flock(fd, LOCK_EX | LOCK_NB), 0);
        QCOMPARE(Gr10Recovery::run(cancelled,h), QString("skipped recovery-in-progress"));
        QCOMPARE(resets, 0); ::close(fd);
        QCOMPARE(Gr10Recovery::run(cancelled,h), QString("restored network-ready"));
    }
    void malformedStateDoesNotAllowAnotherReset() {
        put("/state/attempt.json", "invalid");
        QCOMPARE(Gr10Recovery::run(cancelled,h), QString("skipped state-unavailable"));
        QCOMPARE(resets, 0);
    }
    void invalidEdidOrCapabilityDoesNotReset() {
        put("/sys/class/drm/card0-DP-1/edid", "invalid"); QCOMPARE(Gr10Recovery::run(cancelled,h), QString("skipped unsupported-or-ambiguous-display"));
        display(true); capability=-1; QCOMPARE(Gr10Recovery::run(cancelled,h), QString("skipped connector-vrr-capability-unavailable")); QCOMPARE(resets,0);
    }
};
QTEST_GUILESS_MAIN(TestGr10)
#include "tst_gr10recovery.moc"
