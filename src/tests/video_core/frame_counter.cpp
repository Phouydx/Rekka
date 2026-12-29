// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <chrono>

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/frame_counter.h"
#include "video_core/renderer_vulkan/picture_rates.h"

using namespace std::chrono_literals;
using Vulkan::CounterPicture;
using Vulkan::PictureRates;
using Clock = PictureRates::Clock;

namespace {

/// Plays a game for a while and returns what the counter says at the end.
PictureRates::Rates Play(PictureRates& rates, Clock::time_point& now, double fps, u32 pictures,
                         std::chrono::milliseconds length) {
    const auto step = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>{1.0 / (fps * pictures)});
    for (const auto end = now + length; now < end;) {
        rates.CountFrame(now);
        for (u32 i = 0; i < pictures; ++i) {
            rates.CountPicture(now);
            now += step;
        }
        rates.Update(now);
    }
    return rates.Current();
}

} // namespace

TEST_CASE("PictureRates: without frame generation both numbers are the same", "[video_core]") {
    PictureRates rates;
    Clock::time_point now{10s};
    CHECK(Play(rates, now, 60.0, 1, 3s) == PictureRates::Rates{60, 60});
    CHECK(Play(rates, now, 30.0, 1, 3s) == PictureRates::Rates{30, 30});
}

TEST_CASE("PictureRates: shows the real rate and the rate with drawn pictures", "[video_core]") {
    PictureRates rates;
    Clock::time_point now{10s};
    CHECK(Play(rates, now, 60.0, 2, 3s) == PictureRates::Rates{60, 120});
    CHECK(Play(rates, now, 40.0, 3, 3s) == PictureRates::Rates{40, 120});
}

TEST_CASE("PictureRates: the numbers change at most twice a second", "[video_core]") {
    PictureRates rates;
    Clock::time_point now{10s};
    Play(rates, now, 60.0, 1, 3s);
    int changes = 0;
    // Two seconds in which every frame takes a little longer than the one before
    for (auto gap = 10'000us; now < Clock::time_point{15s}; gap += 200us) {
        rates.CountFrame(now);
        rates.CountPicture(now);
        changes += rates.Update(now) ? 1 : 0;
        now += gap;
    }
    CHECK(changes >= 3);
    CHECK(changes <= 4);
}

TEST_CASE("PictureRates: a pause is not counted as a slow game", "[video_core]") {
    PictureRates rates;
    Clock::time_point now{10s};
    Play(rates, now, 60.0, 2, 3s);
    now += 20s;
    CHECK(Play(rates, now, 60.0, 2, 600ms) == PictureRates::Rates{60, 120});
}

TEST_CASE("CounterPicture: draws readable digits in an opaque box", "[video_core]") {
    const CounterPicture picture = CounterPicture::Make({60, 120}, 1);
    // Six characters of 5 pixels, a pixel between them, and a border of 2.
    REQUIRE(picture.width == 6 * 6 - 1 + 4);
    REQUIRE(picture.height == 7 + 4);
    REQUIRE(picture.pixels.size() == picture.width * picture.height);
    const auto lit = [&](u32 x, u32 y) {
        return picture.pixels[(y + 2) * picture.width + x + 2] == CounterPicture::TextColor;
    };
    // The "1" of 120 is the fourth character: its stem is in the middle, its left side is empty.
    CHECK(lit(3 * 6 + 2, 3));
    CHECK_FALSE(lit(3 * 6, 3));
    // The slash goes from the bottom left to the top right.
    CHECK(lit(2 * 6 + 4, 1));
    CHECK(lit(2 * 6, 5));
    CHECK(std::ranges::all_of(picture.pixels, [](u32 pixel) { return pixel >> 24 == 0xFF; }));
}

TEST_CASE("CounterPicture: grows with the window and stays inside it", "[video_core]") {
    CHECK(CounterPicture::Scale(720) == 2);
    CHECK(CounterPicture::Scale(1080) == 3);
    CHECK(CounterPicture::Scale(2160) == 6);
    CHECK(CounterPicture::Scale(100) == 1);
    CHECK(CounterPicture::Make({60, 120}, 3).width == 3 * CounterPicture::Make({60, 120}, 1).width);
    // Nothing a broken measurement can produce may run out of the buffer.
    const CounterPicture largest = CounterPicture::Make({123456, 4000000000U}, 1);
    CHECK(largest.width <= CounterPicture::MaxWidth);
    CHECK(largest.height <= CounterPicture::MaxHeight);
}
