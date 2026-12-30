// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "rekka/shell/flow_field.h"

namespace {
constexpr int Width = 160;
constexpr int Height = 90;

std::vector<std::uint32_t> Draw(double time) {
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

TEST_CASE("Flow background moves slowly and never jumps", "[common]") {
    REQUIRE(Draw(12.0) == Draw(12.0));
    // Also after the program was open for a week.
    for (const double start : {0.0, 90.0, 604800.0}) {
        CAPTURE(start);
        REQUIRE(LargestChange(Draw(start), Draw(start + 5.0)) > 20);
        for (int i = 0; i < 60; ++i) {
            const double time = start + i / 30.0;
            // Where a thin thread of light passes, an hour of it changes by up to 25.
            REQUIRE(LargestChange(Draw(time), Draw(time + 1.0 / 30.0)) <= 30);
        }
    }
}

TEST_CASE("Flow background is red and leaves room for text", "[common]") {
    std::size_t red = 0;
    std::size_t bright = 0;
    std::size_t all = 0;
    for (int i = 0; i < 100; ++i) {
        for (const std::uint32_t pixel : Draw(i * 7.0)) {
            const auto r = pixel >> 16 & 0xff;
            const auto g = pixel >> 8 & 0xff;
            REQUIRE(pixel >> 24 == 0xff);
            REQUIRE(r >= g);
            red += r > 60;
            bright += g > 120;
            ++all;
        }
    }
    REQUIRE(red > all / 10);
    REQUIRE(bright < all / 100);
}

TEST_CASE("Flow background does not write into a picture that is too small", "[common]") {
    std::vector<std::uint32_t> pixels(10, 7);
    RekkaUI::Flow::Render(pixels, Width, Height, 1.0);
    RekkaUI::Flow::Render(pixels, 0, 0, 1.0);
    REQUIRE(pixels == std::vector<std::uint32_t>(10, 7));
}

TEST_CASE("Flow background sparks start over unseen", "[common]") {
    for (int i = 0; i < RekkaUI::Flow::kSparkCount; ++i) {
        auto last = RekkaUI::Flow::SparkAt(i, 0.0);
        for (int step = 1; step < 3000; ++step) {
            const auto spark = RekkaUI::Flow::SparkAt(i, step / 30.0);
            REQUIRE(spark.alpha >= 0.0f);
            REQUIRE(spark.alpha <= 0.31f);
            if (std::abs(spark.y - last.y) > 0.05f) {
                REQUIRE(last.alpha < 0.02f);
                REQUIRE(spark.alpha < 0.02f);
            }
            last = spark;
        }
    }
}
