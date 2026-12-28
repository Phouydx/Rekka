// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>

/// Lines the console's 60 Hz clock up with the monitor's refresh. Without it the two run side by
/// side with an arbitrary offset, so a finished frame can wait for up to a whole refresh. The clock
/// is only ever nudged by a fraction of a percent, until frames finish just before a refresh.
namespace RL {

/// Follows the monitor's refreshes from timestamps that arrive a little late, as a thread wakes up.
class RefreshTracker {
public:
    explicit RefreshTracker(double hz) : period{1e9 / hz} {}

    void Refresh(std::int64_t now_ns) {
        const double now = static_cast<double>(now_ns);
        if (steady == 0) {
            last = first = now;
            counted = 0.0;
            steady = 1;
            return;
        }
        const double passed = std::round((now - last) / period);
        const double expected = last + passed * period;
        const double error = now - expected;
        if (passed < 1.0 || std::abs(error) > period * 0.15) {
            // One late wake-up means nothing, but many mean that the refreshes have moved.
            if (++strays > 10) {
                steady = strays = 0;
            }
            return;
        }
        strays = 0;
        // Wake-ups are only ever late, so an early one says more about the real time.
        last = expected + error * (error < 0.0 ? 0.5 : 0.05);
        // Count over the whole time, since single gaps vary by more than displays differ.
        counted += passed;
        if (counted >= 60.0) {
            period = (last - first) / counted;
        }
        steady = (std::min)(steady + 1, 60);
    }

    [[nodiscard]] std::int64_t LastNs() const {
        return static_cast<std::int64_t>(last);
    }

    /// Zero until the refreshes have been steady for a second.
    [[nodiscard]] std::int64_t PeriodNs() const {
        return steady < 60 ? 0 : static_cast<std::int64_t>(std::round(period));
    }

private:
    double period;
    double last{};
    double first{};
    double counted{};
    int steady{};
    int strays{};
};

class RefreshLock {
public:
    /// The monitor's refresh: the host time of any one refresh and the time between two. A period of
    /// zero means that it is unknown or not steady, which turns the lock off.
    void SetDisplay(std::int64_t refresh_ns, std::int64_t period_ns) {
        std::scoped_lock lock{mutex};
        refresh = refresh_ns;
        period = period_ns;
        if (period <= 0) {
            wait_ns = 0.0;
            unlocked_ticks = 0;
        }
    }

    /// Call when a new game frame is completely drawn.
    void FrameReady(std::int64_t ready_ns) {
        std::scoped_lock lock{mutex};
        if (period > 0) {
            const double whole = static_cast<double>(period);
            const double since = std::fmod(static_cast<double>(ready_ns - refresh), whole);
            const double wait = since > 0.0 ? whole - since : -since;
            wait_ns = wait_ns == 0.0 ? wait : wait_ns + (wait - wait_ns) * 0.02;
        }
        if (last_tick == 0) {
            return;
        }
        // How long after a tick frames are ready. Only its place within a tick matters, so measure it
        // around the last known value: work close to a whole tick must not flip between 0 and 1.
        const double delay = static_cast<double>(ready_ns - last_tick);
        const double around = count == 0 ? delay : center;
        const double unwrapped = around + Wrap(delay - around, static_cast<double>(TickNs));
        delays[next] = unwrapped;
        next = (next + 1) % delays.size();
        count = (std::min)(count + 1, delays.size());
        center = count == 1 ? unwrapped : center + (unwrapped - center) * 0.05;
        last_ready = ready_ns;
    }

    /// Call on every tick at normal speed. Returns how much longer the next tick should take.
    [[nodiscard]] std::int64_t Tick(std::int64_t tick_ns) {
        std::scoped_lock lock{mutex};
        last_tick = tick_ns;
        locked = false;
        if (!Usable(tick_ns)) {
            return 0;
        }
        auto sorted = delays;
        std::sort(sorted.begin(), sorted.end());
        // Aim for the slow frames, since a frame that just misses a refresh waits for the next one.
        const double slow = sorted[sorted.size() * 95 / 100];
        if (slow - sorted[sorted.size() / 20] > static_cast<double>(period) * 0.5) {
            return 0; // The game's pace is too uneven for any offset to be the right one.
        }
        const double ready = static_cast<double>(tick_ns - refresh) + slow + MarginNs;
        const double late = Wrap(ready, static_cast<double>(period));
        locked = std::abs(late) < MarginNs * 0.5;
        // Lining up takes about two seconds. When it never works, the refreshes move along with the
        // game, as with variable refresh rate, and there is nothing to line up with.
        unlocked_ticks = locked ? 0 : (std::min)(unlocked_ticks + 1, MaxUnlockedTicks);
        if (unlocked_ticks == MaxUnlockedTicks) {
            return 0;
        }
        return static_cast<std::int64_t>(std::clamp(-late * 0.05, -MaxStepNs, MaxStepNs));
    }

    /// Call when ticks stop or run at another speed.
    void Reset() {
        std::scoped_lock lock{mutex};
        last_tick = 0;
        count = next = 0;
        unlocked_ticks = 0;
        locked = false;
    }

    [[nodiscard]] bool IsLocked() const {
        std::scoped_lock lock{mutex};
        return locked;
    }

    /// Mean time from a finished frame to the next refresh, or zero when the display is unknown.
    [[nodiscard]] double WaitMs() const {
        std::scoped_lock lock{mutex};
        return wait_ns / 1e6;
    }

    static constexpr int MaxUnlockedTicks = 600;
    static constexpr std::int64_t TickNs = 1'000'000'000 / 60;
    static constexpr double MarginNs = 2'000'000.0; ///< Slow frames are ready this early.
    static constexpr double MaxStepNs = 100'000.0;  ///< 0.6% of a tick, too little to notice.

private:
    /// Moves a value by whole periods to within half a period of zero.
    static double Wrap(double value, double whole) {
        return value - std::round(value / whole) * whole;
    }

    bool Usable(std::int64_t now) const {
        if (period <= 0 || count < delays.size() || now - last_ready > 250'000'000) {
            return false;
        }
        // Ticks can only stay in step with a refresh rate that is a multiple of (nearly) 60 Hz.
        const double per_tick = std::round(static_cast<double>(TickNs) / static_cast<double>(period));
        return per_tick >= 1.0 && std::abs(per_tick * static_cast<double>(period) - TickNs) <
                                      static_cast<double>(TickNs) * 0.002;
    }

    mutable std::mutex mutex;
    std::int64_t refresh{};
    std::int64_t period{};
    std::int64_t last_tick{};
    std::int64_t last_ready{};
    std::array<double, 60> delays{};
    std::size_t next{};
    std::size_t count{};
    double center{};
    double wait_ns{};
    int unlocked_ticks{};
    bool locked{};
};

inline RefreshLock refresh_lock;

} // namespace RL
