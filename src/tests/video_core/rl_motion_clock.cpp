// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/rl_motion_clock.h"

namespace {

using Vulkan::RLMotionClock;
using Clock = RLMotionClock::Clock;

struct Totals {
    int shown{};
    int drawn{};
    bool ordered{true};
    RLMotionClock::Plan last{};
};

Totals Run(double fps, double refresh_rate, unsigned limit, int frames) {
    RLMotionClock clock;
    Totals totals;
    double content = -1.0;
    const auto start = Clock::time_point{} + std::chrono::hours{1};
    for (int i = 0; i < frames; ++i) {
        const auto arrival =
            start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>{i / fps});
        totals.last = clock.Next(arrival, refresh_rate, limit);
        REQUIRE(totals.last.count >= 1);
        REQUIRE(totals.last.count <= limit);
        for (unsigned j = 0; j < totals.last.count; ++j) {
            const double now = i - 1 + totals.last.phases[j];
            totals.ordered &= now > content;
            content = now;
            ++totals.shown;
            totals.drawn += totals.last.phases[j] < 1.0f;
        }
    }
    return totals;
}

struct Segment {
    double fps;
    int frames;
};

struct Trace {
    int shown{};
    int drawn{};
    bool ordered{true};
    bool valid{true};
    double seconds{};
    RLMotionClock::Plan last{};
};

Trace RunTrace(const std::vector<Segment>& segments, double refresh_rate, unsigned limit) {
    RLMotionClock clock;
    Trace trace;
    double content = -1.0;
    double base = 0.0;
    int index = 0;
    const auto start = Clock::time_point{} + std::chrono::hours{1};
    for (const auto& segment : segments) {
        for (int i = 0; i < segment.frames; ++i, ++index) {
            trace.seconds = base + i / segment.fps;
            const auto arrival =
                start + std::chrono::duration_cast<Clock::duration>(
                            std::chrono::duration<double>{trace.seconds});
            trace.last = clock.Next(arrival, refresh_rate, limit);
            REQUIRE(trace.last.count >= 1);
            REQUIRE(trace.last.count <= limit);
            for (unsigned j = 0; j < trace.last.count; ++j) {
                const float phase = trace.last.phases[j];
                trace.valid &= phase > 0.0f && phase <= 1.0f;
                const double now = index - 1 + phase;
                trace.ordered &= now > content;
                content = now;
                ++trace.shown;
                trace.drawn += phase < 1.0f;
            }
        }
        base += segment.frames / segment.fps;
    }
    return trace;
}

} // Anonymous namespace

TEST_CASE("RLMotionClock[Doubles 30 to 60]", "[video_core]") {
    const auto totals = Run(30.0, 60.0, 2, 301);
    REQUIRE(totals.ordered);
    REQUIRE(totals.shown == 601);
    REQUIRE(totals.drawn == 300);
}

TEST_CASE("RLMotionClock[Leaves a full rate game alone]", "[video_core]") {
    const auto totals = Run(60.0, 59.94, 8, 301);
    REQUIRE(totals.drawn == 0);
    REQUIRE(totals.last.idle);
}

TEST_CASE("RLMotionClock[Fills uneven rates]", "[video_core]") {
    const auto totals = Run(45.0, 60.0, 8, 451);
    REQUIRE(totals.ordered);
    REQUIRE(totals.shown >= 598);
    REQUIRE(totals.shown <= 603);
}

TEST_CASE("RLMotionClock[Shows only finished frames after a gap]", "[video_core]") {
    RLMotionClock clock;
    const auto start = Clock::time_point{} + std::chrono::hours{1};
    REQUIRE(clock.Next(start, 60.0, 2).gap);
    REQUIRE(clock.Next(start + std::chrono::milliseconds{33}, 60.0, 2).count == 2);
    const auto plan = clock.Next(start + std::chrono::seconds{1}, 60.0, 2);
    REQUIRE(plan.gap);
    REQUIRE(plan.count == 1);
}

TEST_CASE("RLMotionClock[Wins back the delay of a late frame]", "[video_core]") {
    using Milliseconds = std::chrono::duration<double, std::milli>;
    RLMotionClock clock;
    const auto start = Clock::time_point{} + std::chrono::hours{1};
    Clock::time_point last{};
    double delay = 0.0;
    for (int i = 0; i < 200; ++i) {
        // One frame takes 10 ms longer on the graphics card than all others.
        const auto finished = start + std::chrono::microseconds{33333} * i;
        const auto ready = finished + std::chrono::milliseconds{i == 50 ? 10 : 0};
        auto plan = clock.Next(finished, 60.0, 2);
        clock.Schedule(plan, ready);
        REQUIRE(plan.first >= ready);
        delay = Milliseconds{plan.first - ready}.count();
        const auto shown = plan.first + plan.spacing * (plan.count - 1);
        if (i > 51) {
            // Pictures never come noticeably early or late because of it.
            const double step = Milliseconds{shown - last}.count();
            REQUIRE(step > 33.3 - 1.5);
            REQUIRE(step < 33.4);
        }
        if (i == 51) {
            REQUIRE(delay > 9.0);
        }
        last = shown;
    }
    REQUIRE(delay < 1.5);
}

TEST_CASE("RLMotionClock[Keeps its distance when frames are often late]", "[video_core]") {
    using Milliseconds = std::chrono::duration<double, std::milli>;
    RLMotionClock clock;
    const auto start = Clock::time_point{} + std::chrono::hours{1};
    Clock::time_point last{};
    double largest = 0.0;
    for (int i = 0; i < 400; ++i) {
        const auto finished = start + std::chrono::microseconds{33333} * i;
        const auto ready = finished + std::chrono::milliseconds{i % 7 == 0 ? 8 : i % 3};
        auto plan = clock.Next(finished, 60.0, 2);
        clock.Schedule(plan, ready);
        REQUIRE(plan.first >= ready);
        if (i > 100) {
            const double step = Milliseconds{plan.first - last}.count();
            largest = (std::max)(largest, std::abs(step - 33.333));
        }
        last = plan.first;
    }
    REQUIRE(largest < 1.5);
}

TEST_CASE("RLMotionClock[Dynamic target FPS tracks fluctuating framerate]", "[video_core]") {
    const std::vector<Segment> segments{{30.0, 120}, {45.0, 120}, {55.0, 120},
                                        {38.0, 120}, {60.0, 120}};
    const auto trace = RunTrace(segments, 120.0, RLMotionClock::MaxPictures);
    REQUIRE(trace.valid);
    REQUIRE(trace.ordered);
    REQUIRE(trace.drawn > 0);
    const double rate = static_cast<double>(trace.shown) / trace.seconds;
    REQUIRE(rate > 118.0);
    REQUIRE(rate < 123.0);
}

TEST_CASE("RLMotionClock[Near-target FPS does not snap to idle]", "[video_core]") {
    const auto totals = Run(55.0, 60.0, RLMotionClock::MaxPictures, 550);
    REQUIRE(totals.ordered);
    REQUIRE(totals.drawn > 0);
    REQUIRE_FALSE(totals.last.idle);
    const double rate = static_cast<double>(totals.shown) * 55.0 / 550.0;
    REQUIRE(rate > 59.0);
    REQUIRE(rate < 61.0);
}

TEST_CASE("RLMotionClock[Sudden FPS drop preserves strict monotonic phases]", "[video_core]") {
    const std::vector<Segment> segments{{60.0, 100}, {24.0, 100}};
    const auto trace = RunTrace(segments, 120.0, RLMotionClock::MaxPictures);
    REQUIRE(trace.ordered);
    REQUIRE(trace.valid);
}

TEST_CASE("RLMotionClock[Above target FPS goes idle]", "[video_core]") {
    const auto totals = Run(140.0, 120.0, RLMotionClock::MaxPictures, 200);
    REQUIRE(totals.drawn == 0);
    REQUIRE(totals.last.idle);
}

namespace {

struct Queue {
    double delay;   ///< Mean time from a frame to its last picture on the screen, in refreshes
    int repeated;   ///< Refreshes without a new picture
    int left_out;
};

/// A display that shows one picture per refresh, with a swapchain of three images.
Queue Simulate(double pictures_per_refresh, bool trim) {
    constexpr int Images = 3;
    Vulkan::RLMotionBacklog backlog;
    Queue result{};
    double now = 0.0;        // In refreshes
    double last_shown = 0.0; // When the last picture handed over reaches the screen
    bool skip = false;
    constexpr int Frames = 20000;
    for (int i = 0; i < Frames; ++i) {
        const double finished = i * 2.0 / pictures_per_refresh;
        // As in the present manager, only the frame is shown when the next one is waiting already.
        const bool behind = now > finished + 2.0 / pictures_per_refresh;
        now = (std::max)(now, finished);
        const int count = behind || skip ? 1 : 2;
        result.left_out += 2 - count;
        for (int j = 0; j < count; ++j) {
            // An image is free once the picture before the ones that fill the queue is replaced.
            now = (std::max)(now, last_shown - (Images - 2));
            const double shown = (std::max)(std::floor(now) + 1.0, last_shown + 1.0);
            result.repeated += static_cast<int>(shown - last_shown) - 1;
            last_shown = shown;
        }
        result.delay += (last_shown - finished) / Frames;
        using Seconds = std::chrono::duration<double>;
        skip = trim && !behind && backlog.Add(Seconds{now - finished}, Seconds{1.0}, count, Images);
    }
    return result;
}

} // Anonymous namespace

TEST_CASE("RLMotionBacklog[Shows frames sooner without losing more pictures]", "[video_core]") {
    // The game is a tenth of a percent faster than the display, like 60 against 59.94 Hz.
    const auto before = Simulate(1.001, false);
    const auto after = Simulate(1.001, true);
    INFO(before.delay << " and " << after.delay << " refreshes, " << before.left_out << " and "
                      << after.left_out << " left out, " << before.repeated << " and "
                      << after.repeated << " repeated");
    REQUIRE(after.delay < before.delay - 0.5);
    REQUIRE(after.left_out <= before.left_out + before.left_out / 5);
    REQUIRE(after.repeated <= before.repeated + 2);
    // A game that is exactly as fast, or slower, is left alone.
    REQUIRE(Simulate(1.0, true).left_out == 0);
    REQUIRE(Simulate(0.999, true).left_out == 0);
}
