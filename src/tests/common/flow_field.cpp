// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "rekka/shell/flow_field.h"

namespace {
constexpr double Frame = 1.0 / 60.0;
constexpr int Width = 160;
constexpr int Height = 90;

std::vector<std::uint32_t> Draw(double time = 0.0) {
    std::vector<std::uint32_t> pixels(Width * Height);
    RekkaUI::Flow::Render(pixels, Width, Height, time);
    return pixels;
}

/// The largest change of one color channel anywhere in the picture.
int LargestChange(const std::vector<std::uint32_t>& a, const std::vector<std::uint32_t>& b) {
    int largest = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        for (const int shift : {0, 8, 16}) {
            largest = std::max(largest, std::abs(static_cast<int>(a[i] >> shift & 0xff) -
                                                 static_cast<int>(b[i] >> shift & 0xff)));
        }
    }
    return largest;
}
} // namespace

TEST_CASE("Flow background drifts slowly and never jumps", "[common]") {
    for (const double start : {0.0, 100.0, 5000.0, 200000.0}) {
        for (int i = 0; i < 30; ++i) {
            const double time = start + i / 30.0;
            REQUIRE(LargestChange(Draw(time), Draw(time + 1.0 / 30.0)) <= 30);
        }
        // It does move, everywhere from one side to the other.
        const auto now = Draw(start);
        const auto later = Draw(start + 4.0);
        for (int part = 0; part < 4; ++part) {
            int moved = 0;
            for (int i = 0; i < Width * Height; ++i) {
                if (i % Width / (Width / 4) == part) {
                    moved += LargestChange({now[i]}, {later[i]}) > 8;
                }
            }
            REQUIRE(moved > Width * Height / 4 / 20);
        }
    }
}

TEST_CASE("Flow background rows are the same whoever draws them", "[common]") {
    constexpr int Large = 1080;
    const RekkaUI::Flow::View view{.width = 700, .height = 500, .step = 1.0 / Large};
    std::vector<std::uint32_t> whole(700 * 500);
    auto shared = whole;
    RekkaUI::Flow::Render(whole, view, 3.0);
    for (const auto [first, end] : {std::pair{333, 500}, {0, 125}, {125, 333}}) {
        RekkaUI::Flow::RenderRows(shared, view, 3.0, {}, first, end);
    }
    REQUIRE(shared == whole);
}

TEST_CASE("Flow background is red and leaves room for text", "[common]") {
    std::size_t red = 0;
    std::size_t bright = 0;
    std::size_t all = 0;
    for (const std::uint32_t pixel : Draw()) {
        const auto r = pixel >> 16 & 0xff;
        const auto g = pixel >> 8 & 0xff;
        REQUIRE(pixel >> 24 == 0xff);
        REQUIRE(r >= g);
        red += r > 60;
        bright += g > 120;
        ++all;
    }
    REQUIRE(red > all / 10);
    REQUIRE(bright < all / 100);
}

TEST_CASE("Flow background does not write into a picture that is too small", "[common]") {
    std::vector<std::uint32_t> pixels(10, 7);
    RekkaUI::Flow::Render(pixels, Width, Height, 0.0);
    RekkaUI::Flow::Render(pixels, 0, 0, 0.0);
    REQUIRE(pixels == std::vector<std::uint32_t>(10, 7));
}

TEST_CASE("Flow background particles come and go unseen", "[common]") {
    RekkaUI::Flow::Embers embers;
    const RekkaUI::Flow::Stir still;
    embers.Advance(0.0, 1.8, still);
    auto last = embers.All();
    for (int step = 1; step < 3000; ++step) {
        embers.Advance(Frame, 1.8, still);
        const auto& now = embers.All();
        for (std::size_t i = 0; i < now.size(); ++i) {
            REQUIRE(now[i].Alpha() >= 0.0f);
            if (std::hypot(now[i].x - last[i].x, now[i].y - last[i].y) > 0.01f) {
                REQUIRE(last[i].Alpha() < 0.02f);
                REQUIRE(now[i].Alpha() < 0.02f);
            }
        }
        last = now;
    }
}

TEST_CASE("Flow background particles are carried along by the pointer and settle", "[common]") {
    RekkaUI::Flow::Embers pushed, left_alone;
    RekkaUI::Flow::Stir stir;
    const RekkaUI::Flow::Stir still;
    const auto advance = [&](double seconds) {
        stir.Advance(seconds);
        pushed.Advance(seconds, 1.8, stir);
        left_alone.Advance(seconds, 1.8, still);
    };
    advance(0.0);
    const auto start = pushed.All();
    stir.MoveTo(0.4, 0.5);
    for (int i = 0; i <= 60; ++i) { // to the right in a second
        stir.MoveTo(0.4 + i / 60.0, 0.5);
        advance(Frame);
    }
    int near = 0;
    float along = 0.0f;
    for (std::size_t i = 0; i < start.size(); ++i) {
        const auto& ember = pushed.All()[i];
        const float moved = ember.x - left_alone.All()[i].x;
        REQUIRE(std::hypot(ember.vx, ember.vy) < 1.4f);
        if (start[i].x > 0.6f && start[i].x < 1.2f && std::abs(start[i].y - 0.5f) < 0.04f) {
            ++near;
            along += moved;
        }
        if (std::abs(start[i].y - 0.5f) > 0.48f) { // far away
            REQUIRE(std::abs(moved) < 0.02f);
        }
    }
    REQUIRE(near > 5);
    REQUIRE(along / static_cast<float>(near) > 0.08f);

    stir.Leave();
    for (int i = 0; i < 60 * 8; ++i) {
        advance(Frame);
    }
    for (const auto& ember : pushed.All()) { // back to drifting
        REQUIRE(std::hypot(ember.vx, ember.vy) < 0.08f);
    }
}

TEST_CASE("Flow background particles stay inside their picture", "[common]") {
    std::vector<std::uint32_t> pixels(Width * Height, 0xff000000u);
    const auto empty = pixels;
    RekkaUI::Flow::DrawEmber(pixels, Width, Height, -40.0f, -40.0f, 2.0f, 1.0f, 0.5f);
    REQUIRE(pixels == empty);
    for (const auto [x, y] : {std::pair{0.0f, 0.0f}, {Width * 1.0f, Height * 1.0f}}) {
        RekkaUI::Flow::DrawEmber(pixels, Width, Height, x, y, 2.0f, 1.0f, 0.5f);
    }
    REQUIRE(pixels.front() == 0xffffbb8au);
    REQUIRE(pixels.back() != empty.back());
}

TEST_CASE("Flow background is the same picture at every size", "[common]") {
    constexpr int Times = 8;
    std::vector<std::uint32_t> large(Width * Times * Height * Times);
    RekkaUI::Flow::Render(large, Width * Times, Height * Times, 0.0);
    const auto small = Draw();
    for (int y = 0; y < Height; ++y) {
        for (int x = 0; x < Width; ++x) {
            int sum = 0;
            for (int i = 0; i < Times * Times; ++i) {
                const int at = (y * Times + i / Times) * Width * Times + x * Times + i % Times;
                sum += static_cast<int>(large[at] >> 16 & 0xff);
            }
            const int red = static_cast<int>(small[y * Width + x] >> 16 & 0xff);
            // The middle of a pixel is brighter than all of it where a thin thread passes.
            REQUIRE(std::abs(sum / (Times * Times) - red) <= 35);
        }
    }
}

TEST_CASE("Flow background draws a part as it is in the whole picture", "[common]") {
    // Drawn on their own grid, so the parts may differ by a rounding step.
    constexpr int Large = 1080;
    constexpr int Wide = 1920;
    std::vector<std::uint32_t> whole(Wide * Large);
    RekkaUI::Flow::Render(whole, Wide, Large, 0.0);
    const RekkaUI::Flow::View view{
        .width = 300, .height = 200, .left = 1201.0 / Large, .top = 533.0 / Large,
        .step = 1.0 / Large};
    std::vector<std::uint32_t> part(300 * 200);
    RekkaUI::Flow::Render(part, view, 0.0);
    int largest = 0;
    for (int y = 0; y < 200; ++y) {
        for (int x = 0; x < 300; ++x) {
            largest = std::max(largest, LargestChange({part[y * 300 + x]},
                                                      {whole[(y + 533) * Wide + x + 1201]}));
        }
    }
    REQUIRE(largest <= 2);
}

TEST_CASE("Flow background shading covers the light", "[common]") {
    using namespace RekkaUI::Flow;
    const View view{.width = Width, .height = Height, .step = 1.0 / Height};
    std::vector<std::uint32_t> pixels(Width * Height);
    Shading shading{.columns = Tint(Width), .rows = Tint(Height)};
    shading.rows.Cover(5, {0.2f, 0.4f, 0.6f}, 1.0f);
    shading.columns.Cover(7, {1.0f, 1.0f, 1.0f}, 1.0f);
    Render(pixels, view, 0.0, shading);
    const auto plain = Draw();
    REQUIRE(LargestChange({pixels[5 * Width + 3]}, {0xff336699u}) <= 1);
    // Columns come after the rows.
    REQUIRE(LargestChange({pixels[5 * Width + 7]}, {0xffffffffu}) <= 1);
    REQUIRE(pixels[6 * Width + 8] == plain[6 * Width + 8]);
}

TEST_CASE("Flow background currents calm down, whatever the pointer does", "[common]") {
    RekkaUI::Flow::Stir stir;
    REQUIRE_FALSE(stir.IsMoving());
    for (int i = 0; i < 240; ++i) {
        if (i % 20 == 0) { // from one side to the other at once
            stir.MoveTo(i % 40 == 0 ? 0.3 : 1.5, i % 60 == 0 ? 0.3 : 0.8);
        }
        stir.Advance(Frame);
        for (const auto& current : stir.Currents()) {
            REQUIRE(std::hypot(current.vx, current.vy) < 1.3f);
        }
    }
    REQUIRE(stir.IsMoving());
    // Coming back in elsewhere is no movement through the picture.
    stir.Leave();
    stir.MoveTo(0.2, 0.2);
    stir.Advance(Frame);
    for (const auto& current : stir.Currents()) {
        REQUIRE(std::hypot(current.vx, current.vy) < 0.001f);
    }
    // A long pause, such as when the computer slept, must not throw it off.
    stir.MoveTo(1.5, 0.8);
    stir.Advance(3600.0);
    REQUIRE_FALSE(stir.IsMoving());
}
