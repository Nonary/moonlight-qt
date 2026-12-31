// SPDX-License-Identifier: GPL-3.0-or-later
// Exercises the Steam Deck module's SDL-free core (steamdeckmotion.h) with a virtual clock: the
// state report decoder against SDL's Steam Deck driver conventions, the "IMU on" feature report
// against Dolphin's bytes, pad matching, the link's keep-alive, rate, focus and detach rules for
// motion, its button merging and trackpad rules for the extras, and the haptic translation and
// queue. No SDL, no device.
#include "../../app/streaming/input/steamdeck/steamdeckmotion.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace SteamDeckMotion;

static int g_Checks, g_Failed;

static void check(bool condition, const char* name)
{
    g_Checks++;
    printf("%s %s\n", condition ? "PASS" : "FAIL", name);
    if (!condition) g_Failed++;
}

static bool near(float a, float b, float eps = 0.001f) { return std::fabs(a - b) < eps; }

struct Sent { uint8_t number, type; float x, y, z; };

static void put16(uint8_t* p, int16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(((uint16_t)v) >> 8);
}

// A Deck state report as the firmware sends it: version 1.0, type 9, length 64.
static std::vector<uint8_t> deckReport(int16_t ax, int16_t ay, int16_t az, int16_t gx, int16_t gy, int16_t gz)
{
    std::vector<uint8_t> r(REPORT_SIZE, 0);
    r[0] = 0x01; r[1] = 0x00; r[2] = 0x09; r[3] = 0x40;
    put16(&r[24], ax); put16(&r[26], ay); put16(&r[28], az);
    put16(&r[30], gx); put16(&r[32], gy); put16(&r[34], gz);
    return r;
}

static void testDecoder()
{
    Sample s;
    // 16384 counts = half of full scale: 1000 deg/s and 1 g.
    std::vector<uint8_t> r = deckReport(16384, -8192, 4096, 16384, -1638, 3277);
    check(decodeReport(r.data(), (int)r.size(), s), "decoder: accepts a Deck state report");
    // SDL's driver: gyro (x, z, -y), accel (x, z, -y).
    check(near(s.gyro[0], 1000.0f), "decoder: gyro x = raw x (deg/s)");
    check(near(s.gyro[1], 3277 * 2000.0f / 32768.0f), "decoder: gyro y = raw z");
    check(near(s.gyro[2], 1638 * 2000.0f / 32768.0f), "decoder: gyro z = -raw y");
    check(near(s.accel[0], 9.80665f), "decoder: accel x = raw x (m/s^2)");
    check(near(s.accel[1], 4096 * 2.0f * 9.80665f / 32768.0f), "decoder: accel y = raw z");
    check(near(s.accel[2], 8192 * 2.0f * 9.80665f / 32768.0f), "decoder: accel z = -raw y");
    check(!s.imuOff, "decoder: moving IMU is not off");

    std::vector<uint8_t> off = deckReport(0, 0, 0, 0, 0, 0);
    check(decodeReport(off.data(), (int)off.size(), s) && s.imuOff, "decoder: all six zero = IMU off");

    std::vector<uint8_t> bad = r;
    bad[2] = 0x01;
    check(!decodeReport(bad.data(), (int)bad.size(), s), "decoder: rejects another report type");
    bad = r;
    bad[0] = 0x02;
    check(!decodeReport(bad.data(), (int)bad.size(), s), "decoder: rejects another version");
    check(!decodeReport(r.data(), 40, s), "decoder: rejects a short report");
    check(!decodeReport(nullptr, 64, s), "decoder: rejects null");
}

static void testImuOnReport()
{
    uint8_t buf[FEATURE_REPORT_SIZE];
    std::memset(buf, 0xAA, sizeof(buf));
    int n = buildImuOnReport(buf, sizeof(buf));
    // Dolphin's packet: report ID 0, ID_SET_SETTINGS_VALUES, length 3, SETTING_IMU_MODE,
    // SEND_RAW_ACCEL | SEND_RAW_GYRO (0x0018 little-endian), the rest zero.
    const uint8_t dolphin[6] = { 0x00, 0x87, 0x03, 0x30, 0x18, 0x00 };
    bool restZero = true;
    for (int i = 6; i < FEATURE_REPORT_SIZE; i++) restZero = restZero && buf[i] == 0;
    check(n == 65, "IMU on: 65 bytes");
    check(std::memcmp(buf, dolphin, 6) == 0, "IMU on: same bytes as Dolphin's Steam Deck backend");
    check(restZero, "IMU on: rest of the report is zero");
    check(buildImuOnReport(buf, 64) == 0, "IMU on: refuses a short buffer");
}

static void testClassify()
{
    check(classifyPad(0x28de, 0x1205, false) == PadKind::DeckControls, "pads: Steam's pad for the Deck (28de:1205, no sensors)");
    check(classifyPad(0x28de, 0x1205, true) == PadKind::Other, "pads: the raw Deck through SDL's driver has its own gyro");
    check(classifyPad(0x28de, 0x11ff, false) == PadKind::SteamVirtualGamepad, "pads: unidentified Steam virtual pad");
    check(classifyPad(0x054c, 0x0ce6, false) == PadKind::Other, "pads: a DualSense is not ours");
    check(classifyPad(0x28de, 0x1302, false) == PadKind::Other, "pads: a Steam Controller (2026) is not ours");
}

static SteamDeckMotionLink::Features features(bool motion, bool extras)
{
    SteamDeckMotionLink::Features f;
    f.motion = motion;
    f.extras = extras;
    return f;
}

struct Harness {
    std::vector<Sent> sent;
    SteamDeckMotionLink link;
    Harness() : link(features(true, false), sinks()) {}
    SteamDeckMotionLink::Sinks sinks()
    {
        SteamDeckMotionLink::Sinks s;
        s.motion = [this](uint8_t n, uint8_t t, float x, float y, float z) { sent.push_back({n, t, x, y, z}); };
        return s;
    }
    // Feeds 250 Hz reports from start to end (ms) with a slowly changing gyro.
    void feed(uint64_t start, uint64_t end, int16_t gx = 1000)
    {
        for (uint64_t t = start; t < end; t += 4) {
            // Real sensors never repeat exactly: a little noise on every axis.
            std::vector<uint8_t> r = deckReport((int16_t)(t % 13), (int16_t)(-16384 + (int)(t % 7)), 0,
                                                (int16_t)(gx + (t % 97)), 0, 0);
            link.handleReport(r.data(), (int)r.size(), t);
        }
    }
    int count(uint8_t type) const
    {
        int c = 0;
        for (const Sent& s : sent) c += s.type == type;
        return c;
    }
};

static void testLink()
{
    {
        Harness h;
        h.feed(1000, 1100);
        check(h.sent.empty(), "link: nothing before a pad is attached");
        h.link.attach(0);
        h.feed(1100, 1200);
        check(h.sent.empty(), "link: nothing until the host asks for motion");
        check(!h.link.keepAliveDue(1200), "link: IMU left alone while nobody wants motion");

        h.link.setRate(0, MOTION_GYRO, 100);
        check(h.link.keepAliveDue(1200), "link: IMU switched on as soon as the host asks");
        check(!h.link.keepAliveDue(1300), "link: not again within a second");
        check(h.link.keepAliveDue(2200), "link: again after a second");

        h.sent.clear();
        h.feed(3000, 4000);
        int gyro = h.count(MOTION_GYRO);
        check(gyro >= 80 && gyro <= 100, "link: 250 Hz decimated to at most the host's 100 Hz");
        check(h.count(MOTION_ACCEL) == 0, "link: no accelerometer until the host asks for it");
        bool allPlayer0 = true;
        for (const Sent& s : h.sent) allPlayer0 = allPlayer0 && s.number == 0;
        check(allPlayer0, "link: samples go to the attached player");

        h.link.setRate(0, MOTION_ACCEL, 50);
        h.sent.clear();
        h.feed(5000, 6000);
        int accel = h.count(MOTION_ACCEL);
        check(accel >= 40 && accel <= 50, "link: accelerometer at the host's 50 Hz");
        bool gravity = false;
        for (const Sent& s : h.sent) {
            if (s.type == MOTION_ACCEL) gravity = near(s.z, 9.80665f, 0.01f);
        }
        check(gravity, "link: Deck lying flat reads 1 g on SDL's z axis");
    }
    {
        Harness h;
        h.link.attach(0);
        h.link.setRate(0, MOTION_GYRO, 100);
        check(h.link.keepAliveDue(0), "IMU off: first keep-alive");
        std::vector<uint8_t> off = deckReport(0, 0, 0, 0, 0, 0);
        for (uint64_t t = 4; t < 400; t += 4) h.link.handleReport(off.data(), (int)off.size(), t);
        check(h.sent.empty(), "IMU off: zeros are not forwarded");
        check(h.link.keepAliveDue(300), "IMU off: switched back on after 250 ms, not a full second");
        SteamDeckMotionLink::Stats s = h.link.takeStats();
        check(s.imuOffReports == 99 && s.keepAlives == 2, "IMU off: counted in the stats");
        check(h.link.takeStats().reports == 0, "stats: reset after taking them");
    }
    {
        // Steam switches the IMU off between keep-alives: it goes back on at once, not up to
        // 250 ms later, and then at the retry interval while it stays off.
        Harness h;
        h.link.attach(0);
        h.link.setRate(0, MOTION_GYRO, 100);
        std::vector<uint8_t> on = deckReport(100, 200, 16384, 10, 20, 30);
        std::vector<uint8_t> off = deckReport(0, 0, 0, 0, 0, 0);
        h.link.handleReport(on.data(), (int)on.size(), 0);
        check(h.link.keepAliveDue(0), "IMU off again: keep-alive at the start");
        h.link.handleReport(on.data(), (int)on.size(), 96);
        check(!h.link.keepAliveDue(96), "IMU off again: nothing while it stays on");
        h.link.handleReport(off.data(), (int)off.size(), 100);
        check(h.link.keepAliveDue(100), "IMU off again: switched back on with the first report showing it off");
        h.link.handleReport(off.data(), (int)off.size(), 104);
        check(!h.link.keepAliveDue(104), "IMU off again: not re-sent on every report");
        h.link.handleReport(off.data(), (int)off.size(), 352);
        check(h.link.keepAliveDue(352), "IMU off again: retried after 250 ms while it stays off");
        h.link.handleReport(on.data(), (int)on.size(), 400);
        h.link.handleReport(off.data(), (int)off.size(), 450);
        check(h.link.keepAliveDue(450), "IMU off again: a new switch-off is answered at once too");
    }
    {
        // With the keep-alive turned off, the IMU is left to Steam (the layout's gyro binding).
        Harness h;
        h.link.setKeepImuOn(false);
        h.link.attach(0);
        h.link.setRate(0, MOTION_GYRO, 100);
        std::vector<uint8_t> on = deckReport(100, 200, 16384, 10, 20, 30);
        std::vector<uint8_t> off = deckReport(0, 0, 0, 0, 0, 0);
        check(!h.link.keepAliveDue(0), "keep-alive off: not sent when motion is wanted");
        h.link.handleReport(off.data(), (int)off.size(), 4);
        check(!h.link.keepAliveDue(4), "keep-alive off: not sent when Steam switches the IMU off");
        h.link.handleReport(on.data(), (int)on.size(), 8);
        check(!h.sent.empty(), "keep-alive off: motion still forwarded while the IMU is on");
        h.link.setKeepImuOn(true);
        check(h.link.keepAliveDue(12), "keep-alive back on: sent at once");
    }
    {
        Harness h;
        h.link.attach(0);
        h.link.setRate(0, MOTION_GYRO, 1000);
        std::vector<uint8_t> r = deckReport(0, -16384, 0, 500, 0, 0);
        for (uint64_t t = 0; t < 40; t += 4) h.link.handleReport(r.data(), (int)r.size(), t);
        check(h.sent.size() == 1, "link: identical samples are not repeated");
    }
    {
        Harness h;
        h.link.attach(0);
        h.link.setRate(0, MOTION_GYRO, 100);
        h.feed(0, 100);
        h.sent.clear();
        h.link.setSuppressed(true);
        check(h.sent.size() == 1 && h.sent[0].type == MOTION_GYRO && h.sent[0].x == 0 && h.sent[0].y == 0 && h.sent[0].z == 0,
              "focus: one zero gyro sample when input is suppressed");
        h.link.setSuppressed(true);
        h.feed(100, 300);
        check(h.sent.size() == 1, "focus: nothing while suppressed, no second zero");
        h.link.setSuppressed(false);
        h.feed(300, 400);
        check(h.count(MOTION_GYRO) > 5, "focus: motion resumes on focus");
    }
    {
        Harness h;
        h.link.attach(2);
        h.link.setRate(2, MOTION_GYRO, 100);
        h.feed(0, 100);
        h.sent.clear();
        h.link.detach();
        check(h.sent.size() == 1 && h.sent[0].number == 2 && h.sent[0].x == 0, "detach: one zero gyro sample for the old player");
        check(h.link.controllerNumber() == -1, "detach: no player");
        h.feed(100, 300);
        check(h.sent.size() == 1, "detach: nothing afterwards");
        check(!h.link.keepAliveDue(5000), "detach: IMU left to Steam");
        h.link.detach();
        check(h.sent.size() == 1, "detach: twice is harmless");
    }
    {
        Harness h;
        h.link.setRate(1, MOTION_GYRO, 50);      // the host asked before the pad was matched
        h.link.setRate(0, MOTION_GYRO, 200);     // another player's request
        h.link.attach(1);
        check(h.link.keepAliveDue(0), "rates: a request made before attaching applies");
        h.feed(0, 1000);
        int gyro = h.count(MOTION_GYRO);
        check(gyro >= 40 && gyro <= 50, "rates: the attached player's 50 Hz, not player 0's 200 Hz");
    }
    {
        Harness h;
        h.link.attach(0);
        h.link.setRate(0, MOTION_GYRO, 100);
        h.feed(0, 100);
        h.sent.clear();
        h.link.setRate(0, MOTION_GYRO, 0);
        check(h.sent.size() == 1 && h.sent[0].x == 0, "rates: gyro turned off sends one zero sample");
        h.feed(100, 300);
        check(h.sent.size() == 1, "rates: nothing after the host turns the gyro off");
        check(!h.link.keepAliveDue(10000), "rates: IMU left to Steam once the host wants no motion");
    }
    {
        Harness h;
        h.link.setRate(99, MOTION_GYRO, 100);
        h.link.attach(99);
        check(h.link.controllerNumber() == -1, "bounds: controller numbers past 15 are ignored");
    }
}

// ----- extras: grips, pad clicks, stick touch, trigger full pull, trackpads -----

struct DeckInput {
    uint32_t lo = 0, hi = 0;                 // ulButtonsL, ulButtonsH
    int16_t lpx = 0, lpy = 0, rpx = 0, rpy = 0;
    uint16_t lpp = 0, rpp = 0;               // pad pressures
    bool imuOff = false;
};

static std::vector<uint8_t> deckReport(const DeckInput& in)
{
    std::vector<uint8_t> r = in.imuOff ? deckReport(0, 0, 0, 0, 0, 0) : deckReport(0, -16384, 0, 0, 0, 0);
    for (int i = 0; i < 4; i++) {
        r[8 + i] = (uint8_t)(in.lo >> (8 * i));
        r[12 + i] = (uint8_t)(in.hi >> (8 * i));
    }
    put16(&r[16], in.lpx); put16(&r[18], in.lpy);
    put16(&r[20], in.rpx); put16(&r[22], in.rpy);
    put16(&r[56], (int16_t)in.lpp); put16(&r[58], (int16_t)in.rpp);
    return r;
}

// SDL's SteamDeckButtons
const uint32_t L_R2 = 0x1, L_L2 = 0x2, L_L5 = 0x8000, L_R5 = 0x10000, L_LPAD_CLICK = 0x20000,
    L_RPAD_CLICK = 0x40000, L_LPAD_TOUCH = 0x80000, L_RPAD_TOUCH = 0x100000, L_A = 0x80;
const uint32_t H_L4 = 0x200, H_R4 = 0x400, H_LSTICK_TOUCH = 0x4000, H_RSTICK_TOUCH = 0x8000, H_QAM = 0x40000;

static void testExtrasDecoder()
{
    Sample s;
    DeckInput in;
    in.hi = H_R4 | H_L4 | H_LSTICK_TOUCH | H_RSTICK_TOUCH | H_QAM;
    in.lo = L_R5 | L_L5 | L_L2 | L_R2 | L_A;
    std::vector<uint8_t> r = deckReport(in);
    check(decodeReport(r.data(), (int)r.size(), s), "extras decoder: accepts the report");
    check(s.extraButtons == (PADDLE1 | PADDLE2 | PADDLE3 | PADDLE4 | LEFT_STICK_TOUCH | RIGHT_STICK_TOUCH
                             | LEFT_TRIGGER_CLICK | RIGHT_TRIGGER_CLICK),
          "extras decoder: grips as paddles 1-4, stick touch, trigger full pull; A and QAM left to Steam");

    in = DeckInput();
    in.hi = H_R4;
    r = deckReport(in);
    decodeReport(r.data(), (int)r.size(), s);
    check(s.extraButtons == PADDLE1, "extras decoder: R4 is paddle 1 (Xbox Elite upper right)");
    in.hi = H_L4; r = deckReport(in); decodeReport(r.data(), (int)r.size(), s);
    check(s.extraButtons == PADDLE2, "extras decoder: L4 is paddle 2 (upper left)");
    in.hi = 0; in.lo = L_R5; r = deckReport(in); decodeReport(r.data(), (int)r.size(), s);
    check(s.extraButtons == PADDLE3, "extras decoder: R5 is paddle 3 (lower right)");
    in.lo = L_L5; r = deckReport(in); decodeReport(r.data(), (int)r.size(), s);
    check(s.extraButtons == PADDLE4, "extras decoder: L5 is paddle 4 (lower left)");

    in = DeckInput();
    in.lo = L_LPAD_CLICK;
    r = deckReport(in); decodeReport(r.data(), (int)r.size(), s);
    check(s.extraButtons == (LEFT_PAD_CLICK | TOUCHPAD_CLICK), "extras decoder: left pad click, also as the touchpad button");
    in.lo = L_RPAD_CLICK;
    r = deckReport(in); decodeReport(r.data(), (int)r.size(), s);
    check(s.extraButtons == (RIGHT_PAD_CLICK | TOUCHPAD_CLICK), "extras decoder: right pad click, also as the touchpad button");

    in = DeckInput();
    in.lo = L_LPAD_TOUCH;
    in.lpx = 16384; in.lpy = 16384; in.lpp = 16384;    // right of centre, above centre, half pressure
    in.rpx = -32768; in.rpy = -32768;                   // not touched
    r = deckReport(in); decodeReport(r.data(), (int)r.size(), s);
    check(s.pads[0].touched && !s.pads[1].touched, "extras decoder: touch bits per pad");
    check(near(s.pads[0].x, 0.75f) && near(s.pads[0].y, 0.25f), "extras decoder: SDL's pad coordinates, (0,0) top left");
    check(near(s.pads[0].pressure, 0.5f), "extras decoder: pressure 0..1");

    in = DeckInput();
    in.imuOff = true;
    in.hi = H_R4;
    r = deckReport(in); decodeReport(r.data(), (int)r.size(), s);
    check(s.imuOff && s.extraButtons == PADDLE1, "extras decoder: buttons decode with the IMU off");
}

struct State { int16_t number, mask; int buttons; uint8_t lt, rt; int16_t lsX, lsY, rsX, rsY; };
struct Touch { uint8_t number, type, pad; uint32_t pointer; float x, y, pressure; };

struct ExtrasHarness {
    std::vector<Sent> motion;
    std::vector<State> states;
    std::vector<Touch> touches;
    SteamDeckMotionLink link;
    explicit ExtrasHarness(bool withMotion = true) : link(features(withMotion, true), sinks()) {}
    SteamDeckMotionLink::Sinks sinks()
    {
        SteamDeckMotionLink::Sinks s;
        s.motion = [this](uint8_t n, uint8_t t, float x, float y, float z) { motion.push_back({n, t, x, y, z}); };
        s.state = [this](int16_t n, int16_t m, int b, uint8_t lt, uint8_t rt, int16_t a, int16_t bb, int16_t c, int16_t d) {
            states.push_back({n, m, b, lt, rt, a, bb, c, d});
        };
        s.touch = [this](uint8_t n, uint8_t t, uint8_t pad, uint32_t p, float x, float y, float pr) {
            touches.push_back({n, t, pad, p, x, y, pr});
        };
        return s;
    }
    void report(const DeckInput& in, uint64_t t = 0)
    {
        std::vector<uint8_t> r = deckReport(in);
        link.handleReport(r.data(), (int)r.size(), t);
    }
};

static void testExtrasButtons()
{
    {
        ExtrasHarness h;
        h.link.attach(0);
        DeckInput grip;
        grip.hi = H_R4;
        h.report(grip);
        check(h.states.empty(), "extras: nothing re-sent before Moonlight sent the pad's first state");
        h.link.sendPadState(0, 0x1, 0x1000 /* A */, 10, 20, 1, 2, 3, 4);
        check(h.states.size() == 1 && h.states[0].buttons == (0x1000 | (int)PADDLE1),
              "extras: a held grip goes out with the pad's next state");

        h.states.clear();
        h.report(grip, 4);
        check(h.states.empty(), "extras: an unchanged grip is not re-sent");
        DeckInput none;
        h.report(none, 8);
        check(h.states.size() == 1 && h.states[0].buttons == 0x1000, "extras: grip released, Steam's buttons kept");
        const State& st = h.states[0];
        check(st.number == 0 && st.mask == 0x1 && st.lt == 10 && st.rt == 20 && st.lsX == 1 && st.lsY == 2
              && st.rsX == 3 && st.rsY == 4,
              "extras: the re-send repeats Steam's pad state exactly");

        h.states.clear();
        DeckInput click;
        click.lo = L_LPAD_CLICK;
        h.report(click, 12);
        check(h.states.size() == 1 && h.states[0].buttons == (0x1000 | (int)(LEFT_PAD_CLICK | TOUCHPAD_CLICK)),
              "extras: a pad click is sent at once");
        h.link.sendPadState(0, 0x1, 0, 0, 0, 0, 0, 0, 0);
        check(h.states.back().buttons == (int)(LEFT_PAD_CLICK | TOUCHPAD_CLICK),
              "extras: a Steam button release keeps the held click");
    }
    {
        ExtrasHarness h;
        h.link.attach(1);
        DeckInput grip;
        grip.hi = H_L4;
        h.report(grip);
        h.link.sendPadState(0, 0x3, 0x2000, 0, 0, 0, 0, 0, 0);
        check(h.states.size() == 1 && h.states[0].number == 0 && h.states[0].buttons == 0x2000,
              "extras: another player's state passes through untouched");
        h.link.sendPadState(1, 0x3, 0, 0, 0, 0, 0, 0, 0);
        h.link.setGamepadMask(0x7);
        h.states.clear();
        h.report(DeckInput());
        check(h.states.size() == 1 && h.states[0].number == 1 && h.states[0].mask == 0x7,
              "extras: a re-send carries the newest gamepad mask");
    }
    {
        ExtrasHarness h;
        h.link.attach(0);
        h.link.sendPadState(0, 0x1, 0, 0, 0, 0, 0, 0, 0);
        DeckInput grip;
        grip.hi = H_R4;
        grip.imuOff = true;
        h.states.clear();
        h.report(grip);
        check(h.states.size() == 1 && h.states[0].buttons == (int)PADDLE1, "extras: grips work while Steam has the IMU off");
    }
    {
        ExtrasHarness h;
        h.link.attach(0);
        h.link.sendPadState(0, 0x1, 0x1000, 0, 0, 0, 0, 0, 0);
        DeckInput grip;
        grip.hi = H_R4;
        h.report(grip);
        h.states.clear();
        h.link.setSuppressed(true);
        check(h.states.size() == 1 && h.states[0].buttons == 0x1000, "extras: focus loss releases a held grip");
        h.report(grip, 4);
        check(h.states.size() == 1, "extras: nothing while suppressed");
        h.link.setSuppressed(false);
        h.report(grip, 8);
        check(h.states.size() == 2 && h.states[1].buttons == (0x1000 | (int)PADDLE1), "extras: grips resume on focus");

        h.states.clear();
        h.link.detach();
        check(h.states.size() == 1 && h.states[0].number == 0 && h.states[0].buttons == 0x1000,
              "extras: detach releases a held grip");
        h.report(grip, 12);
        check(h.states.size() == 1, "extras: nothing after detach");
    }
    {
        ExtrasHarness h(false);
        h.link.attach(0);
        h.link.setRate(0, MOTION_GYRO, 100);
        check(!h.link.keepAliveDue(0), "extras only: the IMU is left to Steam");
        h.link.sendPadState(0, 0x1, 0, 0, 0, 0, 0, 0, 0);
        DeckInput grip;
        grip.hi = H_R4;
        for (uint64_t t = 0; t < 100; t += 4) h.report(grip, t);
        check(h.motion.empty(), "extras only: no motion is sent");
        check(h.states.size() == 2 && h.states[1].buttons == (int)PADDLE1, "extras only: grips are sent");
    }
    {
        int buttons = -1;
        SteamDeckMotionLink plain(features(true, false), SteamDeckMotionLink::Sinks{
            nullptr,
            [&buttons](int16_t, int16_t, int b, uint8_t, uint8_t, int16_t, int16_t, int16_t, int16_t) { buttons = b; },
            nullptr });
        plain.attach(0);
        plain.sendPadState(0, 0x1, 0x1000, 0, 0, 0, 0, 0, 0);
        DeckInput grip;
        grip.hi = H_R4;
        std::vector<uint8_t> r = deckReport(grip);
        plain.handleReport(r.data(), (int)r.size(), 0);
        check(buttons == 0x1000, "motion only: grips are not added");
    }
}

static void testExtrasPads()
{
    ExtrasHarness h;
    h.link.attach(0);
    DeckInput in;
    in.lo = L_LPAD_TOUCH;
    in.lpx = 0; in.lpy = 0; in.lpp = 8192;   // centre of the left pad
    h.report(in, 0);
    check(h.touches.size() == 1 && h.touches[0].type == TOUCH_DOWN && h.touches[0].pad == 0 && h.touches[0].pointer == 0,
          "pads: left pad touch is finger 0 down on touchpad 0");
    check(near(h.touches[0].x, 0.25f) && near(h.touches[0].y, 0.5f) && near(h.touches[0].pressure, 0.25f),
          "pads: left pad in the left half of the touchpad");
    h.report(in, 4);
    check(h.touches.size() == 1, "pads: a resting finger is not repeated");
    in.lpx = 32767;
    h.report(in, 8);
    check(h.touches.size() == 2 && h.touches[1].type == TOUCH_MOVE && near(h.touches[1].x, 0.5f, 0.01f),
          "pads: a moving finger is a move, still in the left half");

    in.lo = L_LPAD_TOUCH | L_RPAD_TOUCH;
    in.rpx = -32768; in.rpy = 32767;          // top left corner of the right pad
    h.report(in, 12);
    check(h.touches.size() == 3 && h.touches[2].type == TOUCH_DOWN && h.touches[2].pointer == 1
          && near(h.touches[2].x, 0.5f) && near(h.touches[2].y, 0.0f, 0.01f),
          "pads: right pad is finger 1, from the middle of the touchpad");

    in.lo = L_RPAD_TOUCH;
    h.report(in, 16);
    check(h.touches.size() == 4 && h.touches[3].type == TOUCH_UP && h.touches[3].pointer == 0,
          "pads: lifting the left finger is an up for finger 0");

    h.link.setSuppressed(true);
    check(h.touches.size() == 5 && h.touches[4].type == TOUCH_UP && h.touches[4].pointer == 1,
          "pads: focus loss lifts the right finger");
    h.report(in, 20);
    check(h.touches.size() == 5, "pads: nothing while suppressed");
    h.link.setSuppressed(false);
    h.report(in, 24);
    check(h.touches.size() == 6 && h.touches[5].type == TOUCH_DOWN, "pads: touch comes back as a new down");
    h.link.detach();
    check(h.touches.size() == 7 && h.touches[6].type == TOUCH_UP, "pads: detach lifts the finger");
    SteamDeckMotionLink::Stats s = h.link.takeStats();
    check(s.touchEvents == 7, "pads: counted in the stats");
}

// Checks a translated write's first bytes (report ID, type, length, payload) and that the rest of
// the 65-byte feature report is zero.
static bool writeIs(const uint8_t* report, const std::vector<uint8_t>& head)
{
    if (std::memcmp(report, head.data(), head.size()) != 0) return false;
    for (int i = (int)head.size(); i < FEATURE_REPORT_SIZE; i++) {
        if (report[i] != 0) return false;
    }
    return true;
}

static bool translates(const std::vector<uint8_t>& in, HapticWrite& out)
{
    return translateHaptic(in.data(), (int)in.size(), out);
}

static void testHapticTranslation()
{
    HapticWrite w;

    check(translates({0x80, 0x01, 0x34, 0x12, 0x78, 0x56, 0xFE, 0xBC, 0x9A, 0x03}, w) &&
          writeIs(w.report, {0x00, 0xEB, 9, 0x01, 0x34, 0x12, 0x78, 0x56, 0xBC, 0x9A, 0xFE, 0x03}) &&
          w.kind == HapticKind::Rumble && !w.stop,
          "haptics: rumble becomes the Deck's rumble command, speeds before gains");
    check(translates({0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0}, w) && w.stop, "haptics: zero rumble is a stop");

    check(translates({0x81, 0x01, 0x90, 0x01, 0x10, 0x27, 0x05, 0x00}, w) &&
          writeIs(w.report, {0x00, 0x8F, 10, 0x01, 0x90, 0x01, 0x10, 0x27, 0x05, 0x00}) &&
          w.kind == HapticKind::Pulse && w.side == 1 && !w.stop,
          "haptics: pulse becomes the Deck's pulse, side passed through, 0 dB normal priority");
    check(translates({0x81, 0x00, 0x90, 0x01, 0x10, 0x27, 0x00, 0x00}, w) && w.stop,
          "haptics: a zero-repeat pulse is a stop");

    check(translates({0x82, 0x00, 0x02, 0xFA}, w) &&
          writeIs(w.report, {0x00, 0xEA, 19, 0x00, 0x02, 0x00, 0xFA}) &&
          w.kind == HapticKind::Command && w.side == 0 && !w.stop,
          "haptics: a click becomes the Deck's haptic command with its gain");
    check(translates({0x82, 0x02, 0x00, 0x00}, w) && w.stop, "haptics: command 0 (off) is a stop");

    check(translates({0x83, 0x01, 0xFD, 0x96, 0x00, 0x20, 0x03, 0x05, 0x00, 0x64}, w) &&
          writeIs(w.report, {0x00, 0xEA, 19, 0x01, 0x03, 0x00, 0xFD, 0x96, 0x00, 0x20, 0x03, 0x00, 0x00,
                             0x05, 0x00, 0x64}) &&
          w.kind == HapticKind::Other,
          "haptics: LFO tone becomes a tone command (frequency, duration, LFO)");
    check(translates({0x83, 0x01, 0x00, 0x96, 0x00, 0xFF, 0xFF, 0x00, 0x00, 0x00}, w) &&
          w.report[3 + 6] == 0xFF && w.report[3 + 7] == 0x7F,
          "haptics: a tone's duration is clamped, never negative (endless) on the Deck");

    check(translates({0x84, 0x02, 0x00, 0xE8, 0x03, 0x64, 0x00, 0xF4, 0x01}, w) &&
          writeIs(w.report, {0x00, 0xEA, 19, 0x02, 0x07, 0x00, 0x00, 0x00, 0x00, 0xE8, 0x03, 0x00, 0x00,
                             0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x00, 0xF4, 0x01}),
          "haptics: log sweep becomes a sweep command (duration, start and end frequency)");

    check(translates({0x85, 0x00, 0x09, 0x02}, w) &&
          writeIs(w.report, {0x00, 0xEA, 19, 0x00, 0x06, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                             0x00, 0x00, 0x00, 0x00, 0x09}),
          "haptics: script becomes a script command with its id and gain");

    check(!translates({0x81, 0x01, 0x90, 0x01, 0x10, 0x27, 0x05}, w), "haptics: wrong length rejected");
    check(!translates({0x81, 0x03, 0x90, 0x01, 0x10, 0x27, 0x05, 0x00}, w), "haptics: side 3 rejected");
    check(!translates({0x82, 0x00, 0x08, 0x00}, w), "haptics: unknown command rejected");
    check(!translates({0x86, 0x00, 0x00, 0x00}, w), "haptics: PCM and unknown ids rejected");
    check(!translateHaptic(nullptr, 4, w), "haptics: no report rejected");

    HapticWrite stop[HAPTIC_STOP_WRITES];
    buildHapticStop(stop);
    check(writeIs(stop[0].report, {0x00, 0x8F, 10, 0x02}) &&
          writeIs(stop[1].report, {0x00, 0xEA, 19, 0x02, 0x00}) &&
          writeIs(stop[2].report, {0x00, 0xEB, 9}) &&
          stop[0].stop && stop[1].stop && stop[2].stop,
          "haptics: stop-all is a zero-count pulse, the off command on both pads, zero rumble");
}

static SteamDeckMotionLink::Features hapticFeatures()
{
    SteamDeckMotionLink::Features f = features(false, true);
    f.haptics = true;
    return f;
}

static bool relay(SteamDeckMotionLink& link, uint16_t number, const std::vector<uint8_t>& report)
{
    return link.steamHaptic(number, report.data(), (int)report.size());
}

static int drain(SteamDeckMotionLink& link, std::vector<std::vector<uint8_t>>* writes = nullptr)
{
    uint8_t out[FEATURE_REPORT_SIZE];
    int n = 0;
    while (link.nextHapticWrite(out)) {
        if (writes) writes->push_back(std::vector<uint8_t>(out, out + FEATURE_REPORT_SIZE));
        n++;
    }
    return n;
}

static void testHapticLink()
{
    const std::vector<uint8_t> pulse = {0x81, 0x01, 0x90, 0x01, 0x10, 0x27, 0x05, 0x00};
    const std::vector<uint8_t> click = {0x82, 0x00, 0x02, 0x00};
    const std::vector<uint8_t> off = {0x82, 0x02, 0x00, 0x00};
    {
        SteamDeckMotionLink link(features(true, true), SteamDeckMotionLink::Sinks{});
        link.attach(0);
        check(!relay(link, 0, pulse) && drain(link) == 0, "haptics link: off unless the option is on");
    }
    {
        SteamDeckMotionLink link(hapticFeatures(), SteamDeckMotionLink::Sinks{});
        check(!relay(link, 0, pulse), "haptics link: not taken before a pad is attached");
        link.attach(1);
        check(!relay(link, 0, pulse), "haptics link: another player's report is left to the Steam Controller driver");
        check(relay(link, 1, pulse) && relay(link, 1, click), "haptics link: the attached pad's reports are taken");
        check(relay(link, 1, {0x82, 0x05, 0x02, 0x00}), "haptics link: an invalid report for the pad is still taken");
        std::vector<std::vector<uint8_t>> writes;
        check(drain(link, &writes) == 2 && writes[0][1] == DECK_HAPTIC_PULSE && writes[1][1] == DECK_HAPTIC_COMMAND,
              "haptics link: written in order, the invalid one dropped");
        SteamDeckMotionLink::Stats s = link.takeStats();
        check(s.hapticPulse[1] == 1 && s.hapticCommand[0] == 1 && s.hapticDropped == 1,
              "haptics link: counted by kind and side byte, the invalid one as dropped");
    }
    {
        SteamDeckMotionLink link(hapticFeatures(), SteamDeckMotionLink::Sinks{});
        link.attach(0);
        relay(link, 0, {0x80, 0, 0, 0, 0x10, 0x00, 0, 0x10, 0x00, 0});
        relay(link, 0, pulse);
        relay(link, 0, {0x80, 0, 0, 0, 0x20, 0x00, 0, 0x20, 0x00, 0});
        std::vector<std::vector<uint8_t>> writes;
        check(drain(link, &writes) == 2 && writes[0][1] == DECK_RUMBLE && writes[0][3 + 3] == 0x20 &&
              writes[1][1] == DECK_HAPTIC_PULSE,
              "haptics link: a newer rumble replaces the queued one in place");
    }
    {
        SteamDeckMotionLink link(hapticFeatures(), SteamDeckMotionLink::Sinks{});
        link.attach(0);
        for (int i = 0; i < HAPTIC_QUEUE_MAX + 1; i++) relay(link, 0, pulse);
        check(link.takeStats().hapticDropped == 1, "haptics link: a full queue drops a new effect");
        relay(link, 0, off);
        std::vector<std::vector<uint8_t>> writes;
        check(drain(link, &writes) == HAPTIC_QUEUE_MAX && writes.back()[1] == DECK_HAPTIC_COMMAND &&
              writes.back()[3 + 1] == 0x00,
              "haptics link: a stop still gets into a full queue, pushing out the oldest effect");
    }
    {
        SteamDeckMotionLink link(hapticFeatures(), SteamDeckMotionLink::Sinks{});
        link.attach(0);
        relay(link, 0, pulse);
        relay(link, 0, click);
        link.detach();
        std::vector<std::vector<uint8_t>> writes;
        check(drain(link, &writes) == HAPTIC_STOP_WRITES && writes[0][1] == DECK_HAPTIC_PULSE &&
              writes[1][1] == DECK_HAPTIC_COMMAND && writes[2][1] == DECK_RUMBLE,
              "haptics link: detach drops what is queued and silences both pads and the rumble");
        check(!relay(link, 0, pulse) && drain(link) == 0, "haptics link: nothing taken after detach");
    }
}

int main()
{
    testDecoder();
    testImuOnReport();
    testClassify();
    testLink();
    testExtrasDecoder();
    testExtrasButtons();
    testExtrasPads();
    testHapticTranslation();
    testHapticLink();
    printf("%d checks, %d failed\n", g_Checks, g_Failed);
    return g_Failed ? 1 : 0;
}
