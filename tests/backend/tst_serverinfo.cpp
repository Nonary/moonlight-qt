#include <QtTest>
#include "backend/nvcomputer.h"

class ServerInfoTest : public QObject
{
    Q_OBJECT

private slots:
    void delayedDiscovery()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("host.ini"), QSettings::IniFormat);
        NvComputer host(settings);
        host.uuid = "pc";
        auto discovery = host.snapshot();
        discovery.serverInfoSequence = 1;
        discovery.state = NvComputer::CS_ONLINE;
        discovery.activeAddress = NvAddress("192.0.2.1", 47989);
        discovery.ipv6Address = NvAddress("2001:db8::1", 47989);
        discovery.currentGameId = 1;
        discovery.clientHdrPeakVersion = 1;

        // A poll finishes while discovery is still resolving the WAN address.
        auto poll = host.snapshot();
        poll.serverInfoSequence = 2;
        poll.state = NvComputer::CS_ONLINE;
        poll.activeAddress = NvAddress("192.0.2.2", 47989);
        poll.currentGameId = 2;
        QVERIFY(host.update(poll));
        QVERIFY(host.update(discovery)); // A new fallback route is still useful.
        const auto launch = host.snapshot();
        QCOMPARE(launch.clientHdrPeakVersion, 0);
        QCOMPARE(launch.currentGameId, 2);
        QVERIFY(launch.activeAddress == poll.activeAddress);
        QVERIFY(launch.ipv6Address == discovery.ipv6Address);

        // Even a poll with no visible changes must supersede older requests.
        poll.serverInfoSequence = 4;
        QVERIFY(!host.update(poll));
        discovery.serverInfoSequence = 3;
        QVERIFY(!host.update(discovery));
        discovery.serverInfoSequence = 5;
        QVERIFY(host.update(discovery));
        QCOMPARE(host.snapshot().clientHdrPeakVersion, 1);
        QCOMPARE(launch.clientHdrPeakVersion, 0);
    }

    void invalidationAndRetry()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("host.ini"), QSettings::IniFormat);
        NvComputer host(settings);
        host.state = NvComputer::CS_ONLINE;
        host.clientHdrPeakVersion = 1;
        auto discovery = host.snapshot();
        discovery.serverInfoSequence = 1;
        using Failure = NvComputer::ServerInfoFailure;
        auto invalidate = [&](quint64 sequence, Failure failure) {
            QWriteLocker guard(&host.lock);
            return host.invalidateServerInfoLocked(sequence, failure);
        };
        QVERIFY(invalidate(2, Failure::IdentityMismatch));
        QVERIFY(!host.update(discovery));
        QCOMPARE(host.snapshot().clientHdrPeakVersion, 0);
        QCOMPARE(host.snapshot().state, NvComputer::CS_ONLINE);

        // A matching response on another address in the same poll is valid.
        auto retry = discovery;
        retry.serverInfoSequence = 2;
        QVERIFY(host.update(retry));
        QVERIFY(invalidate(3, Failure::Offline));
        QVERIFY(!host.update(retry));
        QCOMPARE(host.snapshot().state, NvComputer::CS_OFFLINE);
        QCOMPARE(host.snapshot().clientHdrPeakVersion, 0);

        discovery.serverInfoSequence = 5;
        QVERIFY(host.update(discovery));
        QVERIFY(!invalidate(4, Failure::Offline));
        QVERIFY(!invalidate(4, Failure::IdentityMismatch));
        QCOMPARE(host.snapshot().state, NvComputer::CS_ONLINE);
        QCOMPARE(host.snapshot().clientHdrPeakVersion, 1);
    }
};

QTEST_GUILESS_MAIN(ServerInfoTest)
#include "tst_serverinfo.moc"
