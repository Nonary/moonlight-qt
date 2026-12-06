#include <QtTest>
#include <cstring>
#include <limits>

#include "../../app/backend/clienthdrpeak.h"

namespace
{
void putBe32(QByteArray& buf, qsizetype off, quint32 v)
{
    buf[off] = char((v >> 24) & 0xFF);
    buf[off + 1] = char((v >> 16) & 0xFF);
    buf[off + 2] = char((v >> 8) & 0xFF);
    buf[off + 3] = char(v & 0xFF);
}

QByteArray makeMhc2Icc(double peakNits)
{
    QByteArray b(180, '\0');
    putBe32(b, 0, quint32(b.size()));
    std::memcpy(b.data() + 36, "acsp", 4);
    putBe32(b, 128, 1);
    std::memcpy(b.data() + 132, "MHC2", 4);
    putBe32(b, 136, 144);
    putBe32(b, 140, 36);
    std::memcpy(b.data() + 144, "MHC2", 4);
    putBe32(b, 160, quint32(qint32(std::lround(peakNits * 65536.0))));
    return b;
}

QByteArray makeEdid(uchar eotf, uchar sm, uchar maxLumCode)
{
    auto finish = [](QByteArray& blk) {
        uchar sum = 0;
        for (int i = 0; i < 127; ++i) sum = uchar(sum + uchar(blk[i]));
        blk[127] = char(uchar(0 - sum));
    };
    QByteArray base(128, '\0');
    static constexpr uchar hdr[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    std::memcpy(base.data(), hdr, 8);
    base[126] = 1;
    finish(base);

    QByteArray ext(128, '\0');
    ext[0] = 0x02; ext[1] = 0x03; ext[2] = 11;
    ext[4] = char((7 << 5) | 6); ext[5] = 0x06;
    ext[6] = char(eotf); ext[7] = char(sm); ext[8] = char(maxLumCode);
    finish(ext);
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

    void parsesMhc2IccProfiles()
    {
        QCOMPARE(ClientHdrPeak::parseMhc2PeakNits(makeMhc2Icc(1000.0)), std::optional<int>{1000});
        QByteArray bad = makeMhc2Icc(1000.0);
        bad[36] = 'X';
        QVERIFY(!ClientHdrPeak::parseMhc2PeakNits(bad).has_value());
        QVERIFY(!ClientHdrPeak::parseMhc2PeakNits(QByteArray(100, '\0')).has_value());
    }

    void parsesEdidAndNormalizesLinuxConnectors()
    {
        QCOMPARE(ClientHdrPeak::parseEdidPeakNits(makeEdid(0x0F, 0x01, 126)), std::optional<int>{766});
        QCOMPARE(ClientHdrPeak::parseEdidPeakNits(makeEdid(0x04, 0x01, 138)), std::optional<int>{993});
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
