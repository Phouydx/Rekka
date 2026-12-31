// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

/// The red background, as plain math without Qt. Behind is light that drifts slowly by itself: a
/// glow from below on the right, folded like silk, and threads that cross it. In front of it float
/// particles, which the pointer pushes around. The pointer changes nothing about the light.
namespace RekkaUI::Flow {

struct Color {
    float r, g, b;
};

// The look in one place.
constexpr double kStart = 54.0;     ///< where the folds and threads begin; any number works
constexpr double kSpeed = 0.5;      ///< of the light, 2 is twice as fast
constexpr float kBrightness = 1.0f; ///< of the light, the dark ground stays
constexpr Color kGround{0.0392f, 0.0275f, 0.0314f};
constexpr Color kDeep{0.6200f, 0.0916f, 0.0722f};
constexpr Color kHot{0.9500f, 0.2831f, 0.1253f};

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

/// Which part of the picture is drawn, and how large. The whole picture is 1 high and 16/9 wide.
struct View {
    int width = 0; ///< in pixels
    int height = 0;
    double left = 0.0; ///< of the first pixel
    double top = 0.0;
    double step = 0.0; ///< from one pixel to the next
    bool operator==(const View&) const = default;
};

/// What is painted over the light: for each row or column how much of the light is left, and the
/// color that is added.
struct Tint {
    std::vector<float> keep, r, g, b;

    Tint() = default;
    explicit Tint(int size)
        : keep(static_cast<std::size_t>(size), 1.0f), r(keep.size()), g(keep.size()),
          b(keep.size()) {}

    void Cover(std::size_t at, Color color, float alpha) {
        keep[at] *= 1.0f - alpha;
        r[at] += (color.r - r[at]) * alpha;
        g[at] += (color.g - g[at]) * alpha;
        b[at] += (color.b - b[at]) * alpha;
    }
};

/// The rows are painted first. An empty one changes nothing.
struct Shading {
    Tint columns, rows;
};

/// Follows the pointer with currents that push the particles. Each one follows the one before it on
/// a spring, so they swing along behind the pointer and settle. The unit is the height of the
/// window.
class Stir {
public:
    void MoveTo(double x, double y) {
        if (!inside) {
            // Comes in from somewhere else: that is no movement through the picture.
            followers.fill({.x = x, .y = y});
        }
        target_x = x;
        target_y = y;
        moving = true;
        inside = true;
    }

    void Leave() {
        inside = false;
    }

    void Advance(double seconds) {
        if (!moving) {
            return;
        }
        // Small steps keep the springs stable. After a second or so all is quiet anyway.
        const int steps = std::clamp(static_cast<int>(std::ceil(seconds / kStep)), 1, 2000);
        const double step = (std::min)(seconds / steps, kStep);
        for (int i = 0; i < steps; ++i) {
            double x = target_x;
            double y = target_y;
            double pull = 13.0;
            for (Follower& f : followers) {
                f.vx += (pull * pull * (x - f.x) - 2.0 * pull * f.vx) * step;
                f.vy += (pull * pull * (y - f.y) - 2.0 * pull * f.vy) * step;
                f.x += f.vx * step;
                f.y += f.vy * step;
                x = f.x;
                y = f.y;
                pull *= 0.62;
            }
        }
        moving = std::ranges::any_of(followers, [this](const Follower& f) {
            return std::hypot(f.vx, f.vy) > 0.002 ||
                   std::hypot(f.x - target_x, f.y - target_y) > 0.002;
        });
    }

    /// False when the pointer changes nothing more.
    bool IsMoving() const {
        return moving;
    }

    /// Movement in the fluid around the pointer and where it was a moment ago.
    struct Current {
        float x, y, vx, vy;
        float narrow; ///< 1 / (radius * radius)
        float hold;   ///< 0-1, how firmly it takes things along
    };

    std::array<Current, 3> Currents() const {
        std::array<Current, 3> out{};
        for (std::size_t i = 0; i < out.size(); ++i) {
            const Follower& f = followers[i];
            const double speed = std::hypot(f.vx, f.vy);
            // Gently: a quick stroke doesn't shoot them away.
            const double share = moving ? 1.15 * kFastest / (speed + kFastest) : 0.0;
            const double radius = 0.11 + 0.03 * static_cast<double>(i);
            out[i] = {.x = static_cast<float>(f.x),
                      .y = static_cast<float>(f.y),
                      .vx = static_cast<float>(f.vx * share),
                      .vy = static_cast<float>(f.vy * share),
                      .narrow = static_cast<float>(1.0 / (radius * radius)),
                      .hold = static_cast<float>(moving ? speed / (speed + 0.15) : 0.0)};
        }
        return out;
    }

private:
    struct Follower {
        double x = 0.0, y = 0.0, vx = 0.0, vy = 0.0;
    };
    static constexpr double kStep = 1.0 / 240.0;
    static constexpr double kFastest = 1.1; ///< a current, in window heights per second

    std::array<Follower, 3> followers{};
    double target_x = 0.0, target_y = 0.0;
    bool moving = false;
    bool inside = false;
};

namespace Detail {
constexpr int kNoiseSize = 128;
constexpr int kMaxCell = 32;
/// Each row goes on with its own start, so that a cell can be read from anywhere in it.
constexpr int kNoiseRow = kNoiseSize + kMaxCell;

/// Rounding with noise. A dark gradient would show steps otherwise.
inline const std::array<float, kNoiseRow * kNoiseSize>& Noise() {
    static const auto noise = [] {
        std::array<float, kNoiseRow * kNoiseSize> values;
        std::uint32_t state = 1;
        for (int i = 0; i < kNoiseRow * kNoiseSize; ++i) {
            const int x = i % kNoiseRow;
            float& value = values[static_cast<std::size_t>(i)];
            if (x >= kNoiseSize) {
                value = values[static_cast<std::size_t>(i - kNoiseSize)];
                continue;
            }
            state = state * 1664525u + 1013904223u;
            value = static_cast<float>(state >> 12) / static_cast<float>(1u << 20);
        }
        return values;
    }();
    return noise;
}

/// What changes slowly. Only the threads need to be worked out for every pixel.
enum Field { Deep, Hot, Side0, Side1, Phase, Gain, FieldCount };
using Row = std::array<std::vector<float>, FieldCount>;

/// What is the same for the whole picture.
struct Moment {
    float ax1, ay1, ax2, ay2, ax3, ay3;
    float fold, cloud, fine;
    float heart_x, heart_y;
    std::array<float, 3> line0, line1;

    explicit Moment(double t) {
        const auto angle = [t](double per_second, double start = 0.0) {
            return static_cast<float>(std::fmod(t * per_second + start, 2.0 * 3.14159265358979));
        };
        constexpr double drift_x = -0.050;
        constexpr double drift_y = 0.028;
        ax1 = angle(1.55 * drift_y + 0.130);
        ay1 = angle(1.55 * drift_x + 0.105, 1.7);
        ax2 = angle(2.35 * drift_y - 0.110, 2.1);
        ay2 = angle(2.35 * drift_x + 0.145, 0.4);
        ax3 = angle(3.70 * drift_y + 0.165, 4.0);
        ay3 = angle(3.70 * drift_x - 0.125, 3.1);
        fold = angle(2.6 * drift_x + 1.9 * drift_y);
        cloud = angle(1.3 * drift_y - 1.7 * drift_x + 0.09, 1.0);
        fine = angle(2.2 * drift_x + 0.35);
        heart_x = 1.52f + 0.10f * FastSin(angle(0.083));
        heart_y = 1.10f + 0.06f * FastCos(angle(0.101));
        line0 = {angle(-0.21), angle(0.17), angle(-0.26)};
        line1 = {angle(-0.26, 2.4), angle(0.17, 1.3), angle(-0.26, 3.0)};
    }
};

// These two are functions of their own so that __restrict counts. The compiler only works on many
// numbers at once when it knows that writing one changes none of the others.

inline void SlowRow(const Moment& m, float left, float step, float y,
                    int count, float* __restrict out_deep, float* __restrict out_hot,
                    float* __restrict out_side0, float* __restrict out_side1,
                    float* __restrict out_phase, float* __restrict out_gain) {
    for (int i = 0; i < count; ++i) {
        const float px = left + static_cast<float>(i) * step;
        // Folds: each step bends the last by a slower, finer wave.
        const float qx0 = px * 1.25f;
        const float qy0 = y * 1.25f;
        const float qx1 = qx0 + 0.46f * FastCos(1.55f * qy0 + m.ax1);
        const float qy1 = qy0 + 0.46f * FastCos(1.55f * qx0 + m.ay1);
        const float qx2 = qx1 + 0.30f * FastCos(2.35f * qy1 + m.ax2);
        const float qy2 = qy1 + 0.30f * FastCos(2.35f * qx1 + m.ay2);
        const float qx = qx2 + 0.19f * FastCos(3.70f * qy2 + m.ax3);
        const float qy = qy2 + 0.19f * FastCos(3.70f * qx2 + m.ay3);
        const float fold = 0.5f + 0.5f * FastSin(2.6f * qx + 1.9f * qy + m.fold);
        const float cloud = 0.5f + 0.5f * FastSin(1.3f * qy - 1.7f * qx + m.cloud);
        const float dx = (px - m.heart_x) * 0.78f;
        const float dy = y - m.heart_y;
        const float glow = FastFade(1.55f * (dx * dx + dy * dy));
        const float light = glow * (0.42f + 0.58f * fold) + 0.13f * cloud * fold;

        const float line0 = 0.80f - 0.20f * px + 0.115f * FastSin(px * 1.9f + m.line0[0]) +
                            0.060f * FastSin(px * 3.7f + m.line0[1]);
        const float line1 = 0.63f - 0.20f * px + 0.115f * FastSin(px * 2.5f + m.line1[0]) +
                            0.060f * FastSin(px * 3.7f + m.line1[1]);
        const float wide0 = 0.073f + 0.050f * FastSin(px * 2.3f + m.line0[2]);
        const float wide1 = 0.073f + 0.050f * FastSin(px * 2.3f + m.line1[2]);

        out_deep[i] = light * 0.95f;
        out_hot[i] = glow * glow * (0.10f + 0.42f * fold * fold);
        out_side0[i] = (y - line0) / wide0;
        out_side1[i] = (y - line1) / wide1;
        out_phase[i] = 2.2f * qx + m.fine;
        out_gain[i] = 0.13f + 0.52f * glow;
    }
}

/// A few pixels of one row, between two points of the slow part.
struct Cell {
    std::array<float, FieldCount> from, change;
    const float *along, *noise;
    float row_keep, row_r, row_g, row_b;
    const float *keep, *r, *g, *b;
};

template <bool HasThreads>
inline void DrawCell(std::uint32_t* __restrict out, int count, const Cell& c) {
    for (int k = 0; k < count; ++k) {
        const float along = c.along[k];
        const auto value_of = [&c, along](Field field) {
            return c.from[field] + c.change[field] * along;
        };
        float deep = value_of(Deep);
        float hot = value_of(Hot);
        if constexpr (HasThreads) {
            const float phase = value_of(Phase);
            const auto sheet = [phase](float side) {
                const float fine = 0.5f + 0.5f * FastSin(side * 9.0f + phase);
                return FastFade(side * side) * (0.20f + 0.80f * fine * fine * fine);
            };
            const float threads =
                (sheet(value_of(Side0)) + sheet(value_of(Side1)) * 0.65f) * value_of(Gain);
            deep += threads * 0.45f;
            hot += threads * 0.55f;
        }
        deep *= kBrightness;
        hot *= kBrightness;
        const float keep = c.keep[k];
        const float noise = c.noise[k];
        const auto channel = [&](float ground, float of_deep, float of_hot, float row_add,
                                 float column_add) {
            float value = ground + of_deep * deep + of_hot * hot;
            value = value < 1.0f ? value : 1.0f;
            value = (value * c.row_keep + row_add) * keep + column_add;
            value = value * 255.0f + noise;
            return static_cast<std::uint32_t>(static_cast<int>(value < 255.0f ? value : 255.0f));
        };
        out[k] = 0xff000000u | channel(kGround.r, kDeep.r, kHot.r, c.row_r, c.r[k]) << 16 |
                 channel(kGround.g, kDeep.g, kHot.g, c.row_g, c.g[k]) << 8 |
                 channel(kGround.b, kDeep.b, kHot.b, c.row_b, c.b[k]);
    }
}

/// Threads fade out on both sides of their sheet.
inline bool HasNoThread(float from, float change) {
    constexpr float Far = 3.2f;
    const float to = from + change;
    return (from > Far && to > Far) || (from < -Far && to < -Far);
}
} // namespace Detail

/// Draws the light `time` seconds after the start into a picture (0xffRRGGBB, one row after the
/// other), from the row `first` to the one before `end`. Rows come out the same whichever others are
/// drawn with them, so several threads can share a picture.
inline void RenderRows(std::span<std::uint32_t> pixels, const View& view, double time,
                       const Shading& shading, int first, int end) {
    using namespace Detail;
    const int width = view.width;
    const int height = view.height;
    if (width <= 0 || height <= 0 || !(view.step > 0.0) ||
        pixels.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
        return;
    }
    const Moment moment(kStart + time * kSpeed);

    // The slow part is worked out for every `cell`th pixel, at least 67 times over the height of
    // the picture, and what is between is a straight line. A multiple of 8 suits the processor.
    const int fitting = std::clamp(static_cast<int>(1.0 / (view.step * 67.0)), 1, kMaxCell);
    const int cell = fitting < 8 ? fitting : fitting / 8 * 8;
    const int cells = (width - 1) / cell + 1;
    std::array<Row, 3> memory;
    for (Row& row : memory) {
        for (auto& field : row) {
            field.resize(static_cast<std::size_t>(cells) + 1);
        }
    }
    auto& [upper, lower, middle] = memory;
    int lower_index = -1;
    const auto slow_row = [&](Row& row, int index) {
        SlowRow(moment, static_cast<float>(view.left + 0.5 * view.step),
                static_cast<float>(cell * view.step),
                static_cast<float>(view.top + (index * cell + 0.5) * view.step), cells + 1,
                row[Deep].data(), row[Hot].data(), row[Side0].data(), row[Side1].data(),
                row[Phase].data(), row[Gain].data());
    };
    std::array<float, kMaxCell> along{};
    for (int i = 0; i < cell; ++i) {
        along[static_cast<std::size_t>(i)] = static_cast<float>(i) / static_cast<float>(cell);
    }

    const Tint plain_columns(shading.columns.keep.empty() ? width : 0);
    const Tint plain_rows(shading.rows.keep.empty() ? height : 0);
    const Tint& columns = shading.columns.keep.empty() ? plain_columns : shading.columns;
    const Tint& rows = shading.rows.keep.empty() ? plain_rows : shading.rows;

    for (int y = (std::max)(first, 0); y < (std::min)(end, height); ++y) {
        const auto at = static_cast<std::size_t>(y);
        const bool lit = rows.keep[at] > 0.0f;
        if (lit) {
            const int index = y / cell;
            if (lower_index == index) {
                std::swap(upper, lower);
                slow_row(lower, index + 1);
            } else if (lower_index != index + 1) {
                slow_row(upper, index);
                slow_row(lower, index + 1);
            }
            lower_index = index + 1;
            const float down = along[static_cast<std::size_t>(y % cell)];
            for (std::size_t f = 0; f < FieldCount; ++f) {
                for (std::size_t i = 0; i <= static_cast<std::size_t>(cells); ++i) {
                    middle[f][i] = upper[f][i] + (lower[f][i] - upper[f][i]) * down;
                }
            }
        }

        const float* const noise = Noise().data() + (y % kNoiseSize) * kNoiseRow;
        std::uint32_t* const row = pixels.data() + at * static_cast<std::size_t>(width);
        for (int i = 0; i < cells; ++i) {
            const int x = i * cell;
            Cell c{
                .along = along.data(),
                .noise = noise + x % kNoiseSize,
                .row_keep = rows.keep[at],
                .row_r = rows.r[at],
                .row_g = rows.g[at],
                .row_b = rows.b[at],
                .keep = columns.keep.data() + x,
                .r = columns.r.data() + x,
                .g = columns.g.data() + x,
                .b = columns.b.data() + x,
            };
            for (std::size_t f = 0; f < FieldCount; ++f) {
                const float* const values = middle[f].data() + i;
                c.from[f] = values[0];
                c.change[f] = values[1] - values[0];
            }
            const int count = (std::min)(cell, width - x);
            if (!lit || (HasNoThread(c.from[Side0], c.change[Side0]) &&
                         HasNoThread(c.from[Side1], c.change[Side1]))) {
                DrawCell<false>(row + x, count, c);
            } else {
                DrawCell<true>(row + x, count, c);
            }
        }
    }
}

/// Draws all rows.
inline void Render(std::span<std::uint32_t> pixels, const View& view, double time,
                   const Shading& shading = {}) {
    RenderRows(pixels, view, time, shading, 0, view.height);
}

/// Draws all of the picture.
inline void Render(std::span<std::uint32_t> pixels, int width, int height, double time) {
    Render(pixels, {.width = width, .height = height, .step = height > 0 ? 1.0 / height : 0.0},
           time);
}

/// A particle that floats in the light. The unit is the height of the window.
struct Ember {
    float x = 0.0f, y = 0.0f, vx = 0.0f, vy = 0.0f;
    float age = 0.0f, life = 1.0f; ///< in seconds
    float radius = 1.0f;           ///< in pixels at 100% scaling
    float strength = 0.0f;         ///< 0-1
    float warmth = 0.0f;           ///< 0-1, from pink to orange

    /// Fades in and out, so that none ever appears or disappears at once.
    float Alpha() const {
        return strength * std::sin(std::clamp(age / life, 0.0f, 1.0f) * 3.14159265f);
    }
};

/// Particles in a slow fluid. The pointer drags the fluid along where it moves; the particles are
/// carried with it, glide on for a while and go back to drifting.
class Embers {
public:
    /// `width` is that of the window, in its heights.
    void Advance(double seconds, double width, const Stir& stir) {
        const float right = static_cast<float>(width);
        if (embers.empty()) {
            embers.resize(kCount);
            last_right = right;
            for (Ember& ember : embers) {
                Renew(ember, right);
                ember.age = ember.life * Random();
            }
        }
        // Spread over all of the window again when its shape changes.
        for (Ember& ember : embers) {
            ember.x *= right / last_right;
        }
        last_right = right;
        // After a pause they go on from where they were.
        const float step = static_cast<float>(std::clamp(seconds, 0.0, 0.05));
        clock = std::fmod(clock + step, 10000.0);
        const float t = static_cast<float>(clock);
        for (Ember& ember : embers) {
            float flow_x = 0.022f * std::sin(ember.y * 5.0f + t * 0.21f) +
                           0.012f * std::sin(ember.y * 11.0f - t * 0.33f);
            float flow_y = -0.016f + 0.020f * std::sin(ember.x * 4.0f - t * 0.17f);
            float held = 0.0f;
            for (const Stir::Current& current : stir.Currents()) {
                // What a fluid does around something that moves through it: along with it in the
                // middle, and back around both sides.
                const float dx = ember.x - current.x;
                const float dy = ember.y - current.y;
                const float close = FastFade((dx * dx + dy * dy) * current.narrow);
                const float turn =
                    2.0f * current.narrow * (current.vx * dy - current.vy * dx) * close;
                flow_x += current.vx * close - turn * dy;
                flow_y += current.vy * close + turn * dx;
                held = (std::max)(held, close * current.hold);
            }
            const float follow = 1.0f - std::exp(-step * (kGlide + kGrip * held));
            ember.vx += (flow_x - ember.vx) * follow;
            ember.vy += (flow_y - ember.vy) * follow;
            ember.x += ember.vx * step;
            ember.y += ember.vy * step;
            ember.age += step;
            if (ember.age >= ember.life) {
                Renew(ember, right);
            }
        }
    }

    const std::vector<Ember>& All() const {
        return embers;
    }

private:
    static constexpr std::size_t kCount = 420;
    static constexpr float kGlide = 0.8f; ///< how fast they take on the speed around, per second
    static constexpr float kGrip = 9.0f;  ///< and that much faster where the pointer moves

    float Random() {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(state >> 12) / static_cast<float>(1u << 20);
    }

    void Renew(Ember& ember, float right) {
        const float size = Random();
        ember = {.x = Random() * right,
                 .y = Random() * 1.04f,
                 .life = 9.0f + 14.0f * Random(),
                 .radius = 0.8f + 1.9f * size * size * size,
                 .strength = 0.30f + 0.55f * Random(),
                 .warmth = Random()};
    }

    std::vector<Ember> embers;
    std::uint32_t state = 1;
    double clock = 0.0;
    float last_right = 1.0f;
};

/// Adds round soft lights to a picture. `x` and `y` of the middle and `radius` are in pixels.
inline void DrawEmber(std::span<std::uint32_t> pixels, int width, int height, float x, float y,
                      float radius, float alpha, float warmth) {
    const float reach = radius * 3.2f + 1.0f;
    if (!(alpha > 0.004f) || x < -reach || y < -reach || x > static_cast<float>(width) + reach ||
        y > static_cast<float>(height) + reach) {
        return;
    }
    const int left = (std::max)(0, static_cast<int>(std::floor(x - reach)));
    const int right = (std::min)(width - 1, static_cast<int>(std::ceil(x + reach)));
    const int top = (std::max)(0, static_cast<int>(std::floor(y - reach)));
    const int bottom = (std::min)(height - 1, static_cast<int>(std::ceil(y + reach)));
    const float green = 196.0f - warmth * 19.0f;
    const float blue = 176.0f - warmth * 77.0f;
    for (int row = top; row <= bottom; ++row) {
        std::uint32_t* const line =
            pixels.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(width);
        for (int column = left; column <= right; ++column) {
            const float away = std::hypot(static_cast<float>(column) + 0.5f - x,
                                          static_cast<float>(row) + 0.5f - y);
            const float core = std::clamp(radius + 0.5f - away, 0.0f, 1.0f);
            const float halo = (std::max)(0.0f, 1.0f - away / reach);
            const float cover = alpha * (core + (1.0f - core) * 0.35f * halo * halo);
            std::uint32_t& pixel = line[column];
            const auto mix = [cover, pixel](int shift, float light) {
                const float old = static_cast<float>(pixel >> shift & 255u);
                return static_cast<std::uint32_t>(old + (light - old) * cover + 0.5f) << shift;
            };
            pixel = 0xff000000u | mix(16, 255.0f) | mix(8, green) | mix(0, blue);
        }
    }
}

} // namespace RekkaUI::Flow
