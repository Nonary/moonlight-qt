#include <QtTest>
#include <cstring>
#include <limits>

#include "../../app/backend/clienthdrpeak.h"

namespace
{
void putBe32(QByteArray& buf, int off, quint32 v)
{
    buf[off] = char((v >> 24) & 0xFF);
    buf[off + 1] = char((v >> 16) & 0xFF);
    buf[off + 2] = char((v >> 8) & 0xFF);
    buf[off + 3] = char(v & 0xFF);
}

QByteArray makeMhc2Icc(double peakNits)
{
    QByteArray b(228, '\0');
    putBe32(b, 0, quint32(b.size()));
    b[8] = 4;
    std::memcpy(b.data() + 12, "mntrRGB XYZ ", 12);
    putBe32(b, 24, (2024u << 16) | 2u);
    putBe32(b, 28, (29u << 16) | 12u);
    std::memcpy(b.data() + 36, "acsp", 4);
    putBe32(b, 128, 1);
    std::memcpy(b.data() + 132, "MHC2", 4);
    putBe32(b, 136, 144);
    putBe32(b, 140, 84);
    std::memcpy(b.data() + 144, "MHC2", 4);
    putBe32(b, 152, 2);
    for (int i = 0; i < 3; ++i) {
        putBe32(b, 168 + i * 4, 36 + i * 16);
        std::memcpy(b.data() + 180 + i * 16, "sf32", 4);
        putBe32(b, 192 + i * 16, 65536);
    }
    putBe32(b, 160, quint32(qint32(std::lround(peakNits * 65536.0))));
    return b;
}

void finishBlock(QByteArray& bytes, int start = 0)
{
    uchar sum = 0;
    for (int i = 0; i < 127; ++i) sum = uchar(sum + uchar(bytes[start + i]));
    bytes[start + 127] = char(uchar(0 - sum));
}

QByteArray makeEdid(uchar eotf, uchar sm, uchar maxLumCode)
{
    QByteArray base(128, '\0');
    static constexpr uchar hdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    std::memcpy(base.data(), hdr, 8);
    base[18] = 1; base[19] = 4;
    base[126] = 1;
    finishBlock(base);

    QByteArray ext(128, '\0');
    ext[0] = 0x02; ext[1] = 0x03; ext[2] = 11;
    ext[4] = char((7 << 5) | 6); ext[5] = 0x06;
    ext[6] = char(eotf); ext[7] = char(sm); ext[8] = char(maxLumCode);
    finishBlock(ext);
    return base + ext;
}
}

class ClientHdrPeakTest : public QObject
{
    Q_OBJECT

private slots:
    void normalizesAndGatesQueryArgs()
    {
        QCOMPARE(ClientHdrPeak::normalizeNits(999.4), std::optional<int>{999});
        QCOMPARE(ClientHdrPeak::normalizeNits(999.5), std::optional<int>{1000});
        for (double bad : {0.0, -1.0, 100000.1, std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity()}) {
            QVERIFY(!ClientHdrPeak::normalizeNits(bad).has_value());
        }
        QCOMPARE(ClientHdrPeak::queryArgs("launch", 1, true, {1600, 766}),
                 QStringLiteral("&clientHdrPeakCalibrated=1600&clientHdrPeakEdid=766"));
        QCOMPARE(ClientHdrPeak::queryArgs("resume", 1, true, {0, 766}),
                 QStringLiteral("&clientHdrPeakEdid=766"));
        QCOMPARE(ClientHdrPeak::queryArgs("launch", 0, true, {1600, 766}), QString());
        QCOMPARE(ClientHdrPeak::queryArgs("launch", 1, false, {1600, 766}), QString());
        QCOMPARE(ClientHdrPeak::queryArgs("quit", 1, true, {1600, 766}), QString());
    }

    void requiresExactServerAdvertisement()
    {
        const QString field = "<ClientHdrPeakVersion>1</ClientHdrPeakVersion>";
        const auto version = [](const QString& fields) {
            const auto xml = "<root status_code=\"200\"><uniqueid>pc</uniqueid>" + fields + "</root>";
            return ClientHdrPeak::versionFromServerInfo(xml, "pc");
        };
        QCOMPARE(version("<hostname>pc</hostname>" + field + "<other/>"), 1);
        QCOMPARE(version(""), 0);
        QCOMPARE(version(field + field), 0);
        QCOMPARE(version("<ClientHdrPeakVersion xmlns='other'>1</ClientHdrPeakVersion>"), 0);
        QCOMPARE(version("<nested>" + field + "</nested>"), 0);
        QCOMPARE(version("<ClientHdrPeakVersion>2</ClientHdrPeakVersion>"), 0);
        QCOMPARE(version("<ClientHdrPeakVersion>+1</ClientHdrPeakVersion>"), 0);
        QCOMPARE(ClientHdrPeak::versionFromServerInfo("<root><uniqueid>pc</uniqueid>" + field, "pc"), 0);
    }

    void requiresUnambiguousHostIdentity_data()
    {
        QTest::addColumn<QString>("identity");
        QTest::newRow("missing") << QString();
        QTest::newRow("blank") << QStringLiteral("<uniqueid>   </uniqueid>");
        QTest::newRow("nested") << QStringLiteral("<nested><uniqueid>pc</uniqueid></nested>");
        QTest::newRow("mismatch") << QStringLiteral("<uniqueid>other</uniqueid>");
        QTest::newRow("shadowed") << QStringLiteral("<nested><uniqueid>pc</uniqueid></nested><uniqueid>other</uniqueid>");
        QTest::newRow("duplicate") << QStringLiteral("<uniqueid>pc</uniqueid><uniqueid>other</uniqueid>");
    }

    void requiresUnambiguousHostIdentity()
    {
        QFETCH(QString, identity);
        const auto xml = "<root status_code=\"200\">" + identity +
                         "<ClientHdrPeakVersion>1</ClientHdrPeakVersion></root>";
        QCOMPARE(ClientHdrPeak::versionFromServerInfo(xml, "pc"), 0);
    }

    void launchAndResumeHdrFields()
    {
        const QString legacy = QStringLiteral("&hdrMode=1&clientHdrCapVersion=0&clientHdrCapSupportedFlagsInUint32=0"
                                              "&clientHdrCapMetaDataId=NV_STATIC_METADATA_TYPE_1&clientHdrCapDisplayData=0x0x0x0x0x0x0x0x0x0x0");
        for (const auto verb : {"launch", "resume"}) {
            ClientHdrPeakReport report{1, {1600, 766}};
            QCOMPARE(report.launchHdrArgs(verb, true), legacy + "&clientHdrPeakCalibrated=1600&clientHdrPeakEdid=766");
            QCOMPARE(report.launchHdrArgs(verb, false), QString());
            for (int version : {0, 2}) {
                report.hostVersion = version;
                QCOMPARE(report.launchHdrArgs(verb, true), legacy);
            }
            report.hostVersion = 1;
            report.peak = {0, 0};
            QCOMPARE(report.launchHdrArgs(verb, true), legacy);
            report.peak = {-1, 100000};
            QCOMPARE(report.launchHdrArgs(verb, true), legacy + "&clientHdrPeakEdid=100000");
            report.peak = {1, 100001};
            QCOMPARE(report.launchHdrArgs(verb, true), legacy + "&clientHdrPeakCalibrated=1");
        }
    }

    void matchesOnlyUniqueProbedOrigin()
    {
        const QRect scaled(-3840, 12, 1920, 1080);
        QVector<QRect> displays{{0, 0, 1920, 1080}, {-3840, 12, 3840, 2160}};
        QVERIFY(ClientHdrPeak::matchesProbe(scaled, displays, 1));
        QVERIFY(!ClientHdrPeak::matchesProbe(scaled, displays, 0));
        QVERIFY(!ClientHdrPeak::matchesProbe(scaled, displays, -1));
        QVERIFY(!ClientHdrPeak::matchesProbe(scaled, displays, 2));
        QVERIFY(!ClientHdrPeak::matchesProbe(scaled.translated(0, 1), displays, 1));
        displays.append(scaled);
        QVERIFY(!ClientHdrPeak::matchesProbe(scaled, displays, 1));
    }

    void requiresUniqueConnectedDrmConnector()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QDir drm(root.path());
        auto write = [&](const QString& path, const QByteArray& bytes) {
            QFile f(drm.filePath(path));
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(bytes), qint64(bytes.size()));
        };
        QVERIFY(drm.mkdir("card0-DP-1"));
        write("card0-DP-1/status", "connected\n");
        write("card0-DP-1/enabled", "enabled\n");
        write("card0-DP-1/edid", makeEdid(0x04, 1, 126));
        QCOMPARE(ClientHdrPeak::linuxPeakNits("DisplayPort-1", drm), std::optional<int>{766});
        QCOMPARE(ClientHdrPeak::linuxPeakNits("card0-DisplayPort-1", drm), std::optional<int>{766});
        QVERIFY(!ClientHdrPeak::linuxPeakNits("DP-2", drm));
        QVERIFY(!ClientHdrPeak::linuxPeakNits("card1-DP-1", drm));
        QVERIFY(!ClientHdrPeak::linuxPeakNits(" card1-DP-1 ", drm));
        QVERIFY(!ClientHdrPeak::linuxPeakNits("", drm));
        QVERIFY(drm.mkdir("card1-DP-1"));
        write("card1-DP-1/status", "connected\n");
        write("card1-DP-1/edid", makeEdid(0x04, 1, 138));
        QVERIFY(!ClientHdrPeak::linuxPeakNits("DP-1", drm));
        QCOMPARE(ClientHdrPeak::linuxPeakNits("card1-DP-1", drm), std::optional<int>{993});
        write("card1-DP-1/status", "disconnected\n");
        QCOMPARE(ClientHdrPeak::linuxPeakNits("DP-1", drm), std::optional<int>{766});
        write("card0-DP-1/edid", "invalid");
        QVERIFY(!ClientHdrPeak::linuxPeakNits("DP-1", drm));
    }

    void restrictsProfileToSafeBasename()
    {
        QVERIFY(ClientHdrPeak::isSafeProfileName("Display 1 - HDR.icc"));
        for (const auto name : {"", ".", "..", "C:\\screen.icc", "../test", "dir\\file", "a:b",
                                "AUX.icm", "com1.icc", "NUL", "a.", "a ", "a*", "a\n.icc"}) {
            QVERIFY2(!ClientHdrPeak::isSafeProfileName(name), name);
        }
        QVERIFY(!ClientHdrPeak::isSafeProfileName(QStringLiteral("a\0b")));
    }

    void parsesMhc2IccProfiles()
    {
        QCOMPARE(ClientHdrPeak::parseMhc2PeakNits(makeMhc2Icc(1000.0)), std::optional<int>{1000});
        QByteArray bad = makeMhc2Icc(1000.0);
        bad[36] = 'X';
        QVERIFY(!ClientHdrPeak::parseMhc2PeakNits(bad).has_value());
        QVERIFY(!ClientHdrPeak::parseMhc2PeakNits(QByteArray(100, '\0')).has_value());
    }

    void allowsOnlyCompleteSharedCurves()
    {
        auto icc = makeMhc2Icc(1000);
        putBe32(icc, 172, 36);
        QCOMPARE(ClientHdrPeak::parseMhc2PeakNits(icc), std::optional<int>{1000});
        putBe32(icc, 172, 44);
        std::memcpy(icc.data() + 188, "sf32\0\0\0\0", 8);
        QVERIFY(!ClientHdrPeak::parseMhc2PeakNits(icc));
    }

    void rejectsOverlappingProfileTags()
    {
        auto icc = makeMhc2Icc(1000);
        icc.insert(144, QByteArray(12, '\0'));
        icc.append(QByteArray(8, '\0'));
        putBe32(icc, 0, quint32(icc.size()));
        putBe32(icc, 128, 2);
        putBe32(icc, 136, 156);
        std::memcpy(icc.data() + 144, "test", 4);
        putBe32(icc, 148, 240);
        putBe32(icc, 152, 8);
        std::memcpy(icc.data() + 240, "sf32", 4);
        QCOMPARE(ClientHdrPeak::parseMhc2PeakNits(icc), std::optional<int>{1000});
        putBe32(icc, 148, 156);
        putBe32(icc, 152, 84);
        QCOMPARE(ClientHdrPeak::parseMhc2PeakNits(icc), std::optional<int>{1000});
        // The other tag claims part of MHC2's red curve, in either directory order.
        putBe32(icc, 148, 192);
        putBe32(icc, 152, 8);
        QVERIFY(!ClientHdrPeak::parseMhc2PeakNits(icc));
        icc.replace(132, 24, icc.mid(144, 12) + icc.mid(132, 12));
        QVERIFY(!ClientHdrPeak::parseMhc2PeakNits(icc));
    }

    void rejectsMalformedProfiles_data()
    {
        QTest::addColumn<int>("offset");
        QTest::addColumn<quint32>("value");
        QTest::newRow("wrong length") << 0 << 224u;
        QTest::newRow("invalid version") << 8 << 0u;
        QTest::newRow("reserved version bytes") << 8 << 0x04300001u;
        QTest::newRow("invalid version digits") << 8 << 0x04ff0000u;
        QTest::newRow("reserved ICC header") << 124 << 1u;
        QTest::newRow("non-display") << 12 << 0x70727472u;
        QTest::newRow("invalid color space") << 16 << 0u;
        QTest::newRow("invalid PCS") << 20 << 0u;
        QTest::newRow("invalid leap day") << 24 << ((2023u << 16) | 2u);
        QTest::newRow("invalid time") << 32 << (60u << 16);
        QTest::newRow("tag in directory") << 136 << 132u;
        QTest::newRow("truncated header") << 140 << 32u;
        QTest::newRow("truncated last LUT") << 140 << 80u;
        QTest::newRow("reserved bits") << 148 << 1u;
        QTest::newRow("empty curves") << 152 << 0u;
        QTest::newRow("one sample") << 152 << 1u;
        QTest::newRow("overflowing LUT size") << 152 << 0xffffffffu;
        QTest::newRow("truncated matrix") << 164 << 68u;
        QTest::newRow("matrix overlaps curves") << 164 << 36u;
        QTest::newRow("missing LUT") << 168 << 0u;
        QTest::newRow("LUT in header") << 172 << 8u;
        QTest::newRow("invalid curve signature") << 180 << 0u;
    }

    void rejectsMalformedProfiles()
    {
        QFETCH(int, offset);
        QFETCH(quint32, value);
        auto icc = makeMhc2Icc(1000);
        putBe32(icc, offset, value);
        QVERIFY(!ClientHdrPeak::parseMhc2PeakNits(icc));
    }

    void rejectsInvalidEdidAfterValidPeak_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        auto edid = makeEdid(0x04, 1, 126);
        edid[126] = 2;
        finishBlock(edid);
        QTest::newRow("missing extension") << edid;
        QTest::newRow("empty extension") << edid + QByteArray(128, '\0');
        edid.append(edid.mid(128));
        edid[264] = char(138);
        QTest::newRow("bad later checksum") << edid;
        finishBlock(edid, 256);
        QTest::newRow("conflicting peaks") << edid;
        edid[258] = 0;
        finishBlock(edid, 256);
        QTest::newRow("CTA data with no data collection") << edid;
        edid = makeEdid(0x04, 1, 126);
        edid[130] = 12;
        edid[139] = 5;
        finishBlock(edid, 128);
        QTest::newRow("truncated data block") << edid;
        edid = makeEdid(0x04, 1, 126);
        edid.insert(132, '\0');
        edid.chop(1);
        edid[130] = 12;
        finishBlock(edid, 128);
        QTest::newRow("HDR after CTA padding") << edid;
    }

    void rejectsInvalidEdidAfterValidPeak()
    {
        QFETCH(QByteArray, bytes);
        QVERIFY(!ClientHdrPeak::parseEdidPeakNits(bytes));
    }

    void parsesEdidAndNormalizesLinuxConnectors()
    {
        QCOMPARE(ClientHdrPeak::parseEdidPeakNits(makeEdid(0x0F, 0x01, 126)), std::optional<int>{766});
        QCOMPARE(ClientHdrPeak::parseEdidPeakNits(makeEdid(0x04, 0x01, 138)), std::optional<int>{993});
        auto padded = makeEdid(0x04, 1, 126);
        padded[130] = 16;
        finishBlock(padded, 128);
        QCOMPARE(ClientHdrPeak::parseEdidPeakNits(padded), std::optional<int>{766});
        auto repeated = makeEdid(0x04, 1, 126);
        repeated[126] = 2;
        finishBlock(repeated);
        repeated.append(repeated.mid(128));
        QCOMPARE(ClientHdrPeak::parseEdidPeakNits(repeated), std::optional<int>{766});
        QVERIFY(!ClientHdrPeak::parseEdidPeakNits(makeEdid(0x01, 0x01, 126)).has_value());
        QVERIFY(!ClientHdrPeak::parseEdidPeakNits(makeEdid(0x0F, 0x00, 126)).has_value());
        QVERIFY(!ClientHdrPeak::parseEdidPeakNits(makeEdid(0x0F, 0x01, 0)).has_value());
        QByteArray corrupt = makeEdid(0x0F, 0x01, 126);
        corrupt[255] = char(corrupt[255] ^ 1);
        QVERIFY(!ClientHdrPeak::parseEdidPeakNits(corrupt).has_value());

        QCOMPARE(ClientHdrPeak::normalizeLinuxConnector("card1-HDMI-A-1"), QStringLiteral("HDMI-1"));
        QCOMPARE(ClientHdrPeak::normalizeLinuxConnector("DisplayPort-2"), QStringLiteral("DP-2"));
    }
};

QTEST_APPLESS_MAIN(ClientHdrPeakTest)
#include "tst_clienthdrpeak.moc"
