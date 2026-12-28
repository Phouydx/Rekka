// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cmath>
#include <random>

#include <catch2/catch_test_macros.hpp>

#include "common/rl_refresh_lock.h"

namespace {

struct Result {
    double wait_ms{};     ///< Mean time from a finished frame to the refresh that shows it.
    double missed{};      ///< Share of refreshes without a new frame.
    double fastest_ms{99}; ///< Shortest and longest tick.
    double slowest_ms{};
};

/// Plays a game that starts a frame on every tick, on a monitor that shows the newest frame. Only the
/// second half of the time counts, after the lock had time to settle.
Result Play(double hz, double work_ms, double jitter_ms, double offset_ms, bool lock,
            int ticks = 7200) {
    RL::RefreshLock refresh_lock;
    std::mt19937 rng{1};
    std::uniform_real_distribution<double> noise{-jitter_ms, jitter_ms};
    const double period = 1e9 / hz;
    const double first_refresh = 1e9 + offset_ms * 1e6;
    if (lock) {
        refresh_lock.SetDisplay(static_cast<std::int64_t>(first_refresh),
                                static_cast<std::int64_t>(std::round(period)));
    }
    Result result;
    std::int64_t tick = 1'000'000'000;
    double last_shown = -1;
    int frames = 0;
    int skipped = 0;
    for (int i = 0; i < ticks; ++i) {
        const std::int64_t next = tick + RL::RefreshLock::TickNs + refresh_lock.Tick(tick);
        const double ready = static_cast<double>(tick) + (work_ms + noise(rng)) * 1e6;
        refresh_lock.FrameReady(static_cast<std::int64_t>(ready));
        const double shown = std::ceil((ready - first_refresh) / period);
        if (i > ticks / 2) {
            result.wait_ms += (first_refresh + shown * period - ready) / 1e6;
            skipped += shown - last_shown > std::round(hz / 60.0) + 0.5;
            ++frames;
        }
        last_shown = shown;
        const double length = static_cast<double>(next - tick) / 1e6;
        result.fastest_ms = (std::min)(result.fastest_ms, length);
        result.slowest_ms = (std::max)(result.slowest_ms, length);
        tick = next;
    }
    result.wait_ms /= frames;
    result.missed = static_cast<double>(skipped) / frames;
    return result;
}

} // Anonymous namespace

TEST_CASE("RefreshLock: Frames are ready shortly before a refresh", "[common]") {
    for (const double hz : {59.94, 59.95, 60.0, 60.05, 119.88, 120.0}) {
        for (const double work : {0.5, 4.0, 9.0, 16.5, 21.0}) {
            for (const double offset : {0.0, 5.0, 8.3, 12.0, 16.0}) {
                CAPTURE(hz, work, offset);
                const auto result = Play(hz, work, 0.5, offset, true);
                REQUIRE(result.wait_ms > 1.0);
                REQUIRE(result.wait_ms < 3.6);
                REQUIRE(result.missed == 0.0);
            }
        }
    }
}

TEST_CASE("RefreshLock: Ticks stay within one percent", "[common]") {
    const auto result = Play(59.94, 9.0, 0.5, 8.3, true);
    REQUIRE(result.fastest_ms > 16.666 * 0.99);
    REQUIRE(result.slowest_ms < 16.667 * 1.01);
}

TEST_CASE("RefreshLock: Other refresh rates and uneven games are left alone", "[common]") {
    for (const double hz : {50.0, 59.0, 75.0, 144.0, 165.0}) {
        CAPTURE(hz);
        const auto result = Play(hz, 9.0, 0.5, 8.3, true);
        REQUIRE(result.fastest_ms == result.slowest_ms);
    }
    const auto uneven = Play(60.0, 12.0, 8.0, 8.3, true);
    REQUIRE(uneven.fastest_ms == uneven.slowest_ms);
}

TEST_CASE("RefreshLock: Nothing changes without a known display or after a reset", "[common]") {
    const auto off = Play(60.0, 9.0, 0.5, 8.3, false);
    REQUIRE(off.fastest_ms == off.slowest_ms);

    RL::RefreshLock lock;
    lock.SetDisplay(8'000'000, 16'666'666);
    std::int64_t tick = 1'000'000'000;
    for (int i = 0; i < 100; ++i) {
        tick += RL::RefreshLock::TickNs + lock.Tick(tick);
        lock.FrameReady(tick + 3'000'000);
    }
    REQUIRE(lock.Tick(tick) != 0);
    lock.Reset();
    REQUIRE(lock.Tick(tick) == 0);
}

TEST_CASE("RefreshLock: Gives up when refreshes follow the game", "[common]") {
    RL::RefreshLock lock;
    std::int64_t tick = 1'000'000'000;
    std::int64_t extra = 0;
    for (int i = 0; i < 2000; ++i) {
        extra = lock.Tick(tick);
        tick += RL::RefreshLock::TickNs + extra;
        lock.FrameReady(tick + 9'000'000);
        lock.SetDisplay(tick + 9'100'000, 16'666'667); // Variable refresh rate
    }
    REQUIRE(extra == 0);
}

TEST_CASE("RefreshTracker: Finds refreshes behind late wake-ups", "[common]") {
    std::mt19937 rng{1};
    std::exponential_distribution<double> late{1.0 / 100'000.0};
    std::uniform_int_distribution<int> rare{0, 49};
    const double period = 1e9 / 59.95;
    RL::RefreshTracker tracker{60.0};
    const auto run = [&](double start) {
        double worst = 0;
        for (int i = 0; i < 3000; ++i) {
            if (rare(rng) == 0) {
                continue; // Missed one
            }
            const double real = start + i * period;
            const double delay = late(rng) + (rare(rng) == 0 ? 6e6 : 0.0);
            tracker.Refresh(static_cast<std::int64_t>(real + delay));
            if (i > 1000) {
                REQUIRE(tracker.PeriodNs() > 0);
                REQUIRE(std::abs(static_cast<double>(tracker.PeriodNs()) - period) < 1'500.0);
                const double off = static_cast<double>(tracker.LastNs()) - real;
                worst = (std::max)(worst, std::abs(off - std::round(off / period) * period));
            }
        }
        return worst;
    };
    REQUIRE(tracker.PeriodNs() == 0);
    REQUIRE(run(1e9) < 400'000.0);
    // The refreshes move, as after a change of resolution.
    REQUIRE(run(100e9 + 5e6) < 400'000.0);
}
