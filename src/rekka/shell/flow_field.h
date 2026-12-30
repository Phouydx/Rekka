// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

/// The moving red background, as plain math without Qt. It is the picture of the PS5 version: a
/// glow from below on the right, folded like silk, and threads of light that cross it. Everything
/// is a function of the time in seconds, so any moment can be drawn again.
namespace RekkaUI::Flow {

struct Color {
    float r, g, b;
};

// The look in one place.
constexpr double kSpeed = 1.0;      ///< 2 is twice as fast
constexpr float kBrightness = 1.0f; ///< of the light, the dark ground stays
constexpr Color kGround{0.0392f, 0.0275f, 0.0314f};
constexpr Color kDeep{0.6200f, 0.0916f, 0.0722f};
constexpr Color kHot{0.9500f, 0.2831f, 0.1253f};
constexpr int kSparkCount = 60;

/// The picture is laid out on a screen of this size.
constexpr double kScreenWidth = 1920.0;
constexpr double kScreenHeight = 1080.0;

constexpr float kPi = 3.14159265f;

/// Sine with an error below 0.002, simple enough for the compiler to do many at once.
inline float FastSin(float x) {
    const float turns = x * (0.5f / kPi);
    x -= 2.0f * kPi * static_cast<float>(static_cast<int>(turns + (turns < 0.0f ? -0.5f : 0.5f)));
    const float y = (4.0f / kPi) * x - (4.0f / (kPi * kPi)) * x * std::fabs(x);
    return 0.225f * (y * std::fabs(y) - y) + y;
}

inline float FastCos(float x) {
    return FastSin(x + 0.5f * kPi);
}

/// e to the power of -x, for x from 0.
inline float FastFade(float x) {
    float y = 1.0f - x * (1.0f / 64.0f);
    y = y > 0.0f ? y : 0.0f;
    y *= y;
    y *= y;
    y *= y;
    y *= y;
    y *= y;
    return y * y;
}

/// Draws the moment `time` into a small picture (0xffRRGGBB, one row after the other). It is meant
/// to be stretched.
inline void Render(std::span<std::uint32_t> pixels, int width, int height, double time) {
    if (width <= 0 || height <= 0 ||
        pixels.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
        return;
    }
    // Starts at a good-looking moment.
    const double t = 40.0 + time * kSpeed;
    // The time only enters as an angle. Taking off whole turns here keeps the numbers small, so
    // the picture is still smooth after days.
    const auto angle = [t](double per_second, double start = 0.0) {
        return static_cast<float>(std::fmod(t * per_second + start, 2.0 * 3.14159265358979));
    };
    constexpr double drift_x = -0.050;
    constexpr double drift_y = 0.028;
    const float ax1 = angle(1.55 * drift_y + 0.130);
    const float ay1 = angle(1.55 * drift_x + 0.105, 1.7);
    const float ax2 = angle(2.35 * drift_y - 0.110, 2.1);
    const float ay2 = angle(2.35 * drift_x + 0.145, 0.4);
    const float ax3 = angle(3.70 * drift_y + 0.165, 4.0);
    const float ay3 = angle(3.70 * drift_x - 0.125, 3.1);
    const float a_fold = angle(2.6 * drift_x + 1.9 * drift_y);
    const float a_cloud = angle(1.3 * drift_y - 1.7 * drift_x + 0.09, 1.0);
    const float a_fine = angle(2.2 * drift_x + 0.35);
    const float heart_x = 1.52f + 0.10f * FastSin(angle(0.083));
    const float heart_y = 1.10f + 0.06f * FastCos(angle(0.101));

    constexpr std::size_t Sheets = 2;
    struct Sheet {
        std::vector<float> line, narrow;
    };
    std::array<Sheet, Sheets> sheets;
    std::vector<float> across(static_cast<std::size_t>(width));
    for (int x = 0; x < width; ++x) {
        across[static_cast<std::size_t>(x)] = (static_cast<float>(x) + 0.5f) /
                                              static_cast<float>(width) *
                                              static_cast<float>(kScreenWidth / kScreenHeight);
    }
    for (std::size_t i = 0; i < Sheets; ++i) {
        const float n = static_cast<float>(i);
        const double k = static_cast<double>(i);
        const float a1 = angle(-(0.21 + 0.05 * k), 2.4 * k);
        const float a2 = angle(0.17, 1.3 * k);
        const float a3 = angle(-0.26, 3.0 * k);
        for (const float px : across) {
            sheets[i].line.push_back(0.80f - 0.20f * px - 0.17f * n +
                                     0.115f * FastSin(px * (1.9f + 0.6f * n) + a1) +
                                     0.060f * FastSin(px * 3.7f + a2));
            const float wide = 0.055f + 0.050f * FastSin(px * 2.3f + a3);
            sheets[i].narrow.push_back(1.0f / (std::fabs(wide) + 0.018f));
        }
    }

    const float* const px_row = across.data();
    const float* const line0 = sheets[0].line.data();
    const float* const line1 = sheets[1].line.data();
    const float* const narrow0 = sheets[0].narrow.data();
    const float* const narrow1 = sheets[1].narrow.data();
    for (int y = 0; y < height; ++y) {
        const float py = (static_cast<float>(y) + 0.5f) / static_cast<float>(height);
        std::uint32_t* const out =
            pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        for (int x = 0; x < width; ++x) {
            const float px = px_row[x];
            // Folds: each step bends the last by a slower, finer wave.
            const float qx0 = px * 1.25f;
            const float qy0 = py * 1.25f;
            const float qx1 = qx0 + 0.46f * FastCos(1.55f * qy0 + ax1);
            const float qy1 = qy0 + 0.46f * FastCos(1.55f * qx0 + ay1);
            const float qx2 = qx1 + 0.30f * FastCos(2.35f * qy1 + ax2);
            const float qy2 = qy1 + 0.30f * FastCos(2.35f * qx1 + ay2);
            const float qx = qx2 + 0.19f * FastCos(3.70f * qy2 + ax3);
            const float qy = qy2 + 0.19f * FastCos(3.70f * qx2 + ay3);
            const float fold = 0.5f + 0.5f * FastSin(2.6f * qx + 1.9f * qy + a_fold);
            const float cloud = 0.5f + 0.5f * FastSin(1.3f * qy - 1.7f * qx + a_cloud);
            const float dx = (px - heart_x) * 0.78f;
            const float dy = py - heart_y;
            const float glow = FastFade(1.55f * (dx * dx + dy * dy));
            const float light = glow * (0.42f + 0.58f * fold) + 0.13f * cloud * fold;

            const auto sheet = [&](float line, float narrow, float strength) {
                const float side = (py - line) * narrow;
                const float fine = 0.5f + 0.5f * FastSin(side * 9.0f + 2.2f * qx + a_fine);
                return FastFade(side * side) * (0.20f + 0.80f * fine * fine * fine) * strength;
            };
            const float threads =
                (sheet(line0[x], narrow0[x], 1.0f) + sheet(line1[x], narrow1[x], 0.65f)) *
                (0.13f + 0.52f * glow);

            const float deep = (light * 0.95f + threads * 0.45f) * kBrightness;
            const float hot =
                (glow * glow * (0.10f + 0.42f * fold * fold) + threads * 0.55f) * kBrightness;
            const float r = (kGround.r + kDeep.r * deep + kHot.r * hot) * 255.0f + 0.5f;
            const float g = (kGround.g + kDeep.g * deep + kHot.g * hot) * 255.0f + 0.5f;
            const float b = (kGround.b + kDeep.b * deep + kHot.b * hot) * 255.0f + 0.5f;
            out[x] = 0xff000000u |
                     static_cast<std::uint32_t>(static_cast<int>(r < 255.0f ? r : 255.0f)) << 16 |
                     static_cast<std::uint32_t>(static_cast<int>(g < 255.0f ? g : 255.0f)) << 8 |
                     static_cast<std::uint32_t>(static_cast<int>(b < 255.0f ? b : 255.0f));
        }
    }
}

struct Spark {
    float x, y;   ///< 0-1 over the window
    float radius; ///< in pixels at 100% scaling
    float alpha;  ///< 0-1
    float warmth; ///< 0-1, from pink to orange
};

/// Small embers that rise slowly. Each one fades in and out and comes back at another place.
inline Spark SparkAt(int index, double time) {
    const double t = time * kSpeed;
    const auto random = [index](double salt) {
        const double value = std::sin(index * 127.1 + salt * 311.7) * 43758.5453;
        return value - std::floor(value);
    };
    const double life = 14.0 + random(1.0) * 16.0;
    const double age = t / life + random(2.0);
    const double round = std::floor(age);
    const double progress = age - round;
    const double sway = std::sin(t * (0.25 + random(3.0) * 0.35) + random(4.0) * 6.28) * 28.0;
    const double rise = (11.0 + random(6.0) * 20.0) * life * progress;
    return {
        .x = static_cast<float>(random(5.0 + round) + sway / kScreenWidth),
        .y = static_cast<float>(0.15 + random(50.5 + round) * 0.95 - rise / kScreenHeight),
        .radius = static_cast<float>(0.8 + random(7.0) * 1.4),
        .alpha = static_cast<float>(std::sin(progress * 3.14159265) * (0.12 + random(8.0) * 0.18)),
        .warmth = static_cast<float>(random(9.0)),
    };
}

} // namespace RekkaUI::Flow
