// SPDX-License-Identifier: GPL-3.0-or-later
// Plain C++ test for streaming/input/dualsenseuserlevels.h (no Qt, no SDL).

#include "streaming/input/dualsenseuserlevels.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace UL = DualSenseUserLevels;

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(cond)) {                                                           \
            ++g_failures;                                                        \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                        \
    } while (0)

inline bool sameBytes(const uint8_t* a, const uint8_t* b, size_t n)
{
    return std::memcmp(a, b, n) == 0;
}

// ---------------------------------------------------------------- shapeHaptic

inline void testShapeHaptic()
{
    const int16_t values[] = {0, 1, -1, 1000, -1000, 20000, -20000, 32767, -32768};
    for (int16_t v : values)
        CHECK(UL::shapeHaptic(v, 100) == v);

    CHECK(UL::shapeHaptic(1000, 200) == 2000);
    CHECK(UL::shapeHaptic(1000, 50) == 500);

    const int16_t big = UL::shapeHaptic(30000, 400);
    CHECK(big >= 30000);
    CHECK(big > 0);
    CHECK(big <= 32767);

    CHECK(UL::shapeHaptic(-32768, 400) < 0);
    CHECK(UL::shapeHaptic(-32768, 400) >= -32768);

    // Negative symmetry: shape(-s) == -shape(s). Saturation is asymmetric by
    // one LSB (the clamp is [-1, 32767/32768]), so allow a difference of 1.
    const int16_t samples[] = {1000, 12000, 20000, 30000};
    for (int16_t s : samples) {
        for (int pct : {50, 150, 200, 400}) {
            const int pos = UL::shapeHaptic(s, pct);
            const int neg = UL::shapeHaptic(static_cast<int16_t>(-s), pct);
            CHECK(std::abs(neg + pos) <= 1);
        }
    }
}

// ------------------------------------------------------------ PCM scaling

inline void testPcm()
{
    // Two frames, two channels each, int16 little-endian.
    // L=1000, R=-1000, L=4000, R=-4000
    const uint8_t original[8] = {0xE8, 0x03, 0x18, 0xFC, 0xA0, 0x0F, 0x60, 0xF0};

    uint8_t buf[8];

    std::memcpy(buf, original, sizeof(buf));
    UL::scaleHapticsPcm(buf, 2, 100);
    CHECK(sameBytes(buf, original, sizeof(buf)));

    std::memcpy(buf, original, sizeof(buf));
    UL::scaleSpeakerPcm(buf, 2, 100);
    CHECK(sameBytes(buf, original, sizeof(buf)));

    // Haptics 50%: 1000 -> 500 (F4 01), -1000 -> -500 (0C FE).
    std::memcpy(buf, original, sizeof(buf));
    UL::scaleHapticsPcm(buf, 2, 50);
    CHECK(buf[0] == 0xF4 && buf[1] == 0x01);
    CHECK(buf[2] == 0x0C && buf[3] == 0xFE);

    // Speaker 25%: 4000 -> 1000 (E8 03), -4000 -> -1000 (18 FC).
    std::memcpy(buf, original, sizeof(buf));
    UL::scaleSpeakerPcm(buf, 2, 25);
    CHECK(buf[4] == 0xE8 && buf[5] == 0x03);
    CHECK(buf[6] == 0x18 && buf[7] == 0xFC);
    CHECK(buf[0] == 0xFA && buf[1] == 0x00); // 1000 -> 250
    CHECK(buf[2] == 0x06 && buf[3] == 0xFF); // -1000 -> -250 (0xFF06)

    // Speaker 0%: everything silent.
    std::memcpy(buf, original, sizeof(buf));
    UL::scaleSpeakerPcm(buf, 2, 0);
    for (uint8_t b : buf)
        CHECK(b == 0);
}

// ------------------------------------------------------------------ set()

inline void testSet()
{
    UL::set(20, 100, 100);
    CHECK(UL::hapticsPercent.load() == 50);
    UL::set(-5, 100, 100);
    CHECK(UL::hapticsPercent.load() == 0);
    UL::set(0, 100, 100);
    CHECK(UL::hapticsPercent.load() == 0);
    UL::set(999, 100, 100);
    CHECK(UL::hapticsPercent.load() == 400);

    UL::set(100, 150, 100);
    CHECK(UL::speakerPercent.load() == 100);
    UL::set(100, -3, 100);
    CHECK(UL::speakerPercent.load() == 0);

    UL::set(100, 100, 200);
    CHECK(UL::triggerPercent.load() == 150);
    UL::set(100, 100, -1);
    CHECK(UL::triggerPercent.load() == 0);

    UL::set(100, 100, 100);
}

// ------------------------------------------------------- trigger effects

inline void testSimpleTriggers()
{
    // 0x01 Simple_Feedback: p[1]
    {
        uint8_t type = 0x01;
        uint8_t p[10] = {0, 200, 0, 0, 0, 0, 0, 0, 0, 0};
        uint8_t orig[10];
        std::memcpy(orig, p, 10);
        CHECK(!UL::scaleTriggerEffect(type, p, 100));
        CHECK(type == 0x01 && sameBytes(p, orig, 10));
        CHECK(UL::scaleTriggerEffect(type, p, 50));
        CHECK(type == 0x01 && p[1] == 100);
        std::memcpy(p, orig, 10);
        CHECK(UL::scaleTriggerEffect(type, p, 150));
        CHECK(p[1] == 255);
        std::memcpy(p, orig, 10);
        CHECK(UL::scaleTriggerEffect(type, p, 0));
        CHECK(type == 0x05);
        CHECK(p[0] == 0 && p[1] == 0);
    }
    // 0x02 Simple_Weapon: p[2]
    {
        uint8_t type = 0x02;
        uint8_t p[10] = {0, 0, 200, 0, 0, 0, 0, 0, 0, 0};
        CHECK(UL::scaleTriggerEffect(type, p, 50));
        CHECK(type == 0x02 && p[2] == 100);
        p[2] = 200;
        CHECK(UL::scaleTriggerEffect(type, p, 150));
        CHECK(p[2] == 255);
        p[2] = 200;
        CHECK(UL::scaleTriggerEffect(type, p, 0));
        CHECK(type == 0x05);
        for (uint8_t b : p)
            CHECK(b == 0);
    }
    // 0x06 Simple_Vibration: p[1]
    {
        uint8_t type = 0x06;
        uint8_t p[10] = {0, 200, 0, 0, 0, 0, 0, 0, 0, 0};
        CHECK(UL::scaleTriggerEffect(type, p, 50));
        CHECK(type == 0x06 && p[1] == 100);
        p[1] = 200;
        CHECK(UL::scaleTriggerEffect(type, p, 150));
        CHECK(p[1] == 255);
    }
    // 0x11 Limited_Feedback: p[1], max 10
    {
        uint8_t type = 0x11;
        uint8_t p[10] = {0, 8, 0, 0, 0, 0, 0, 0, 0, 0};
        CHECK(!UL::scaleTriggerEffect(type, p, 100));
        CHECK(UL::scaleTriggerEffect(type, p, 50));
        CHECK(type == 0x11 && p[1] == 4);
        p[1] = 8;
        CHECK(UL::scaleTriggerEffect(type, p, 150));
        CHECK(p[1] == 10);
    }
    // 0x12 Limited_Weapon: p[2], max 10
    {
        uint8_t type = 0x12;
        uint8_t p[10] = {0, 0, 8, 0, 0, 0, 0, 0, 0, 0};
        CHECK(UL::scaleTriggerEffect(type, p, 50));
        CHECK(type == 0x12 && p[2] == 4);
        p[2] = 8;
        CHECK(UL::scaleTriggerEffect(type, p, 150));
        CHECK(p[2] == 10);
    }
}

inline void testZoneTriggers()
{
    // 0x21 Feedback: zone0 strength 8 (field 7), zone1 strength 4 (field 3).
    // zones = 0x0003, forces = 7 | (3 << 3) = 0x1F.
    {
        uint8_t type = 0x21;
        uint8_t p[10] = {0x03, 0x00, 0x1F, 0, 0, 0, 0, 0, 0, 0};
        uint8_t orig[10];
        std::memcpy(orig, p, 10);
        CHECK(!UL::scaleTriggerEffect(type, p, 100));
        CHECK(sameBytes(p, orig, 10));

        // 50%: zone0 8->4 (field 3), zone1 4->2 (field 1) => forces 3 | (1 << 3) = 0x0B.
        CHECK(UL::scaleTriggerEffect(type, p, 50));
        const uint8_t exp50[10] = {0x03, 0x00, 0x0B, 0, 0, 0, 0, 0, 0, 0};
        CHECK(type == 0x21 && sameBytes(p, exp50, 10));

        // 150%: zone0 8->8 (clamped), zone1 4->6 (field 5) => forces 7 | (5 << 3) = 0x2F.
        std::memcpy(p, orig, 10);
        CHECK(UL::scaleTriggerEffect(type, p, 150));
        CHECK(type == 0x21 && p[0] == 0x03 && p[1] == 0x00 && p[2] == 0x2F);

        // 0%: off.
        std::memcpy(p, orig, 10);
        CHECK(UL::scaleTriggerEffect(type, p, 0));
        CHECK(type == 0x05);
        for (uint8_t b : p)
            CHECK(b == 0);
    }
    // 0x21 at 10%: a lone zone of strength 4 rounds to 0 => cleared => off.
    {
        uint8_t type = 0x21;
        uint8_t p[10] = {0x01, 0x00, 0x18, 0, 0, 0, 0, 0, 0, 0}; // strength 4 in zone 0
        CHECK(UL::scaleTriggerEffect(type, p, 10));
        CHECK(type == 0x05);
        for (uint8_t b : p)
            CHECK(b == 0);
    }
    // 0x21 at 10%: zone0 strength 8 -> 1 (field 0) kept, zone1 strength 4 -> 0 cleared.
    {
        uint8_t type = 0x21;
        uint8_t p[10] = {0x03, 0x00, 0x1F, 0, 0, 0, 0, 0, 0, 0};
        CHECK(UL::scaleTriggerEffect(type, p, 10));
        const uint8_t exp[10] = {0x01, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0};
        CHECK(type == 0x21 && sameBytes(p, exp, 10));
    }
    // 0x26 Vibration uses the same zone layout.
    {
        uint8_t type = 0x26;
        uint8_t p[10] = {0x03, 0x00, 0x1F, 0, 0, 0, 0, 0, 0, 0};
        CHECK(UL::scaleTriggerEffect(type, p, 50));
        const uint8_t exp[10] = {0x03, 0x00, 0x0B, 0, 0, 0, 0, 0, 0, 0};
        CHECK(type == 0x26 && sameBytes(p, exp, 10));
    }
}

inline void testWeaponBowMachine()
{
    // 0x25 Weapon: strength in bits 0-2 of p[2], other bits kept.
    {
        uint8_t type = 0x25;
        uint8_t p[10] = {0, 0, 0xC0 | 7, 0, 0, 0, 0, 0, 0, 0}; // strength 8
        CHECK(UL::scaleTriggerEffect(type, p, 50));
        CHECK(type == 0x25 && p[2] == 0xC3); // 8 -> 4 (field 3)

        uint8_t p2[10] = {0, 0, 0x00, 0, 0, 0, 0, 0, 0, 0}; // strength 1
        CHECK(UL::scaleTriggerEffect(type, p2, 10));
        CHECK(type == 0x05);
        for (uint8_t b : p2)
            CHECK(b == 0);
    }
    // 0x22 Bow: strength bits0-2 (value-1), snap bits3-5 (value-1).
    {
        uint8_t type = 0x22;
        uint8_t p[10] = {0, 0, 0x2F, 0, 0, 0, 0, 0, 0, 0}; // strength 8, snap 6
        CHECK(UL::scaleTriggerEffect(type, p, 50));
        // strength 8 -> 4 (field 3), snap 6 -> 3 (field 2) => 3 | (2 << 3) = 0x13
        CHECK(type == 0x22 && p[2] == 0x13 && p[3] == 0);

        // Strength 1 at 10% rounds to 0 => off.
        uint8_t type2 = 0x22;
        uint8_t p2[10] = {0, 0, 0x08, 0, 0, 0, 0, 0, 0, 0}; // strength 1, snap 2
        CHECK(UL::scaleTriggerEffect(type2, p2, 10));
        CHECK(type2 == 0x05);
        for (uint8_t b : p2)
            CHECK(b == 0);

        // Snap min 1: strength 8 -> 1 (field 0), snap 1 -> 0 rounds, clamped to 1 (field 0).
        uint8_t type3 = 0x22;
        uint8_t p3[10] = {0, 0, 0x07, 0, 0, 0, 0, 0, 0, 0};
        CHECK(UL::scaleTriggerEffect(type3, p3, 10));
        CHECK(type3 == 0x22 && p3[2] == 0x00);
    }
    // 0x27 Machine: raw amplitudes A bits0-2, B bits3-5, clamped 0..7.
    {
        uint8_t type = 0x27;
        uint8_t p[10] = {0, 0, 0x40 | (4 << 3) | 6, 0, 0, 0, 0, 0, 0, 0}; // A=6, B=4
        CHECK(UL::scaleTriggerEffect(type, p, 50));
        // A 6->3, B 4->2 => 0x40 | (2 << 3) | 3 = 0x53
        CHECK(type == 0x27 && p[2] == 0x53);

        uint8_t p2[10] = {0, 0, 0x40 | (4 << 3) | 6, 0, 0, 0, 0, 0, 0, 0};
        CHECK(UL::scaleTriggerEffect(type, p2, 150));
        // A 6->9 clamped 7, B 4->6 => 0x40 | (6 << 3) | 7 = 0x77
        CHECK(p2[2] == 0x77);

        uint8_t p3[10] = {0, 0, 0x40 | (4 << 3) | 6, 0, 0, 0, 0, 0, 0, 0};
        CHECK(UL::scaleTriggerEffect(type, p3, 0));
        CHECK(type == 0x05);
    }
    // Unknown / galloping / off modes are unchanged at 50%.
    {
        uint8_t type = 0x23;
        uint8_t p[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        uint8_t orig[10];
        std::memcpy(orig, p, 10);
        CHECK(!UL::scaleTriggerEffect(type, p, 50));
        CHECK(type == 0x23 && sameBytes(p, orig, 10));

        uint8_t type2 = 0x00;
        uint8_t p2[10] = {0};
        CHECK(!UL::scaleTriggerEffect(type2, p2, 50));
        CHECK(!UL::scaleTriggerEffect(type2, p2, 0));
        CHECK(type2 == 0x00);

        uint8_t type3 = 0x05;
        CHECK(!UL::scaleTriggerEffect(type3, p2, 0));
        CHECK(type3 == 0x05);
    }
}

int main()
{
    testShapeHaptic();
    testPcm();
    testSet();
    testSimpleTriggers();
    testZoneTriggers();
    testWeaponBowMachine();

    const int passed = g_checks - g_failures;
    std::printf("tst_dualsenseuserlevels: %d/%d checks passed, %d failed\n",
                passed, g_checks, g_failures);
    return g_failures ? 1 : 0;
}
