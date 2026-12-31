// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <cmath>
#include <algorithm>
#include <cstring>

// User-selected output levels for DualSense haptics, speaker and adaptive
// triggers. Header-only and free of Qt/SDL so it can be unit tested directly.
namespace DualSenseUserLevels {

inline std::atomic<int> hapticsPercent{100};   // 0 = off, else 50..400
inline std::atomic<int> speakerPercent{100};   // 0..100
inline std::atomic<int> triggerPercent{100};   // 0..150

inline void set(int haptics, int speaker, int trigger)
{
    hapticsPercent.store(haptics <= 0 ? 0 : std::clamp(haptics, 50, 400),
                         std::memory_order_relaxed);
    speakerPercent.store(std::clamp(speaker, 0, 100), std::memory_order_relaxed);
    triggerPercent.store(std::clamp(trigger, 0, 150), std::memory_order_relaxed);
}

// Soft clip above half of full scale.
inline int16_t shapeHaptic(int16_t s, int percent)
{
    if (percent == 100) return s;
    float x = (static_cast<float>(s) / 32768.0f) * (static_cast<float>(percent) / 100.0f);
    const float a = std::fabs(x);
    if (a > 0.5f) {
        const float y = 0.5f + 0.5f * std::tanh((a - 0.5f) / 0.5f);
        x = x < 0.0f ? -y : y;
    }
    x = std::clamp(x, -1.0f, 32767.0f / 32768.0f);
    return static_cast<int16_t>(std::lrint(x * 32768.0f));
}

inline int16_t readLe16(const uint8_t* p)
{
    return static_cast<int16_t>(static_cast<uint16_t>(
        static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8)));
}

inline void writeLe16(uint8_t* p, int16_t v)
{
    const uint16_t u = static_cast<uint16_t>(v);
    p[0] = static_cast<uint8_t>(u & 0xFF);
    p[1] = static_cast<uint8_t>((u >> 8) & 0xFF);
}

// pcm: frames * 2 channels * int16 little-endian.
inline void scaleHapticsPcm(uint8_t* pcm, uint16_t frames, int percent)
{
    if (percent == 100) return;
    const size_t samples = static_cast<size_t>(frames) * 2;
    for (size_t i = 0; i < samples; ++i) {
        uint8_t* p = pcm + i * 2;
        writeLe16(p, shapeHaptic(readLe16(p), percent));
    }
}

// pcm: frames * 2 channels * int16 little-endian. Linear gain, percent <= 100.
inline void scaleSpeakerPcm(uint8_t* pcm, uint16_t frames, int percent)
{
    if (percent == 100) return;
    const size_t samples = static_cast<size_t>(frames) * 2;
    for (size_t i = 0; i < samples; ++i) {
        uint8_t* p = pcm + i * 2;
        const int32_t s = readLe16(p);
        const int32_t v = s * static_cast<int32_t>(percent) / 100;
        writeLe16(p, static_cast<int16_t>(v));
    }
}

namespace detail {

inline int clampInt(long v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return static_cast<int>(v);
}

// Scales a 1..8 strength; result clamped to 0..8 (0 means the zone is dropped).
inline int scale3(int strength, int percent)
{
    const long r = std::lround(strength * percent / 100.0);
    return clampInt(r, 0, 8);
}

// Scales a raw byte value; result clamped to 0..max.
inline uint8_t scaleByte(uint8_t v, int percent, int max)
{
    const long r = std::lround(v * percent / 100.0);
    return static_cast<uint8_t>(clampInt(r, 0, max));
}

inline void setOff(uint8_t& type, uint8_t* p)
{
    type = 0x05;
    std::memset(p, 0, 10);
}

// Feedback (0x21) and Vibration (0x26): 10 zones, 3-bit strengths.
inline void scaleZoneEffect(uint8_t& type, uint8_t* p, int percent)
{
    uint32_t zones = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
    uint32_t forces = static_cast<uint32_t>(p[2]) |
                      (static_cast<uint32_t>(p[3]) << 8) |
                      (static_cast<uint32_t>(p[4]) << 16) |
                      (static_cast<uint32_t>(p[5]) << 24);
    for (unsigned i = 0; i < 10; ++i) {
        if (!((zones >> i) & 1u)) continue;
        const unsigned shift = 3 * i;
        const int s = static_cast<int>((forces >> shift) & 7u) + 1;
        const int n = scale3(s, percent);
        const uint32_t mask = 7u << shift;
        if (n == 0) {
            zones &= ~(1u << i);
            forces &= ~mask;
        } else {
            forces = (forces & ~mask) | (static_cast<uint32_t>(n - 1) << shift);
        }
    }
    p[0] = static_cast<uint8_t>(zones & 0xFF);
    p[1] = static_cast<uint8_t>((zones >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>(forces & 0xFF);
    p[3] = static_cast<uint8_t>((forces >> 8) & 0xFF);
    p[4] = static_cast<uint8_t>((forces >> 16) & 0xFF);
    p[5] = static_cast<uint8_t>((forces >> 24) & 0xFF);
    if (zones == 0) setOff(type, p);
}

} // namespace detail

// Scales one adaptive trigger effect in place. Returns true if anything changed.
inline bool scaleTriggerEffect(uint8_t& type, uint8_t* p, int percent)
{
    if (percent == 100) return false;

    if (percent <= 0) {
        if (type == 0x05 || type == 0x00) return false;
        detail::setOff(type, p);
        return true;
    }

    const uint8_t origType = type;
    uint8_t orig[10];
    std::memcpy(orig, p, sizeof(orig));

    switch (type) {
    case 0x01: // Simple_Feedback
        p[1] = detail::scaleByte(p[1], percent, 255);
        break;
    case 0x02: // Simple_Weapon
        p[2] = detail::scaleByte(p[2], percent, 255);
        break;
    case 0x06: // Simple_Vibration
        p[1] = detail::scaleByte(p[1], percent, 255);
        break;
    case 0x11: // Limited_Feedback
        p[1] = detail::scaleByte(p[1], percent, 10);
        break;
    case 0x12: // Limited_Weapon
        p[2] = detail::scaleByte(p[2], percent, 10);
        break;
    case 0x21: // Feedback
    case 0x26: // Vibration
        detail::scaleZoneEffect(type, p, percent);
        break;
    case 0x25: { // Weapon
        const int n = detail::scale3((p[2] & 7) + 1, percent);
        if (n == 0) {
            detail::setOff(type, p);
        } else {
            p[2] = static_cast<uint8_t>((p[2] & ~7) | (n - 1));
        }
        break;
    }
    case 0x22: { // Bow: bits0-2 strength-1, bits3-5 snapForce-1
        uint32_t w = static_cast<uint32_t>(p[2]) | (static_cast<uint32_t>(p[3]) << 8);
        const int strength = detail::scale3(static_cast<int>(w & 7u) + 1, percent);
        if (strength == 0) {
            detail::setOff(type, p);
            break;
        }
        int snap = detail::scale3(static_cast<int>((w >> 3) & 7u) + 1, percent);
        if (snap < 1) snap = 1;
        w = (w & ~0x3Fu) | static_cast<uint32_t>(strength - 1) |
            (static_cast<uint32_t>(snap - 1) << 3);
        p[2] = static_cast<uint8_t>(w & 0xFF);
        p[3] = static_cast<uint8_t>((w >> 8) & 0xFF);
        break;
    }
    case 0x27: { // Machine: raw amplitudes A (bits0-2) and B (bits3-5), 0..7
        const int a = detail::clampInt(
            std::lround((p[2] & 7) * percent / 100.0), 0, 7);
        const int b = detail::clampInt(
            std::lround(((p[2] >> 3) & 7) * percent / 100.0), 0, 7);
        p[2] = static_cast<uint8_t>((p[2] & ~0x3F) | a | (b << 3));
        break;
    }
    default:
        // 0x00, 0x05, 0x23 Galloping and unknown modes are left untouched.
        return false;
    }

    return type != origType || std::memcmp(orig, p, sizeof(orig)) != 0;
}

} // namespace DualSenseUserLevels
