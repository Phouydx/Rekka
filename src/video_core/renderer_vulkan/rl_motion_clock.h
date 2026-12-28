// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace Vulkan {

/// Decides which pictures to show for every finished frame, and when to show them.
/// The caller supplies all times and performs any wait, so this can be tested on its own.
class RLMotionClock {
public:
    using Clock = std::chrono::steady_clock;

    static constexpr std::uint32_t MaxPictures = 8;

    struct Plan {
        /// Where each picture lies between the previous frame (0) and this one (1).
        /// A picture at 1 is the frame itself, all others have to be drawn.
        std::array<float, MaxPictures> phases{1.0f};
        std::uint32_t count{1};
        /// When to show the first one, which Schedule fills in, and the time from each to the next.
        Clock::time_point first{};
        Clock::duration spacing{};
        /// The game already fills every refresh, so motion does not need to be tracked.
        bool idle{};
        /// There is nothing sensible to draw between the previous frame and this one.
        bool gap{};
        /// The pictures fill every refresh of the display.
        bool fills_display{};
    };

    /// @param arrival When the frame was finished.
    /// @param refresh_rate Refresh rate of the display in Hz.
    /// @param limit Most pictures to show per frame.
    Plan Next(Clock::time_point arrival, double refresh_rate, std::uint32_t limit) {
        using Seconds = std::chrono::duration<double>;
        limit = std::clamp(limit, 1U, MaxPictures);
        Plan plan{};
        const bool has_last = last_arrival != Clock::time_point{};
        const double latest = Seconds{arrival - last_arrival}.count();
        last_arrival = arrival;
        if (!has_last || latest <= 0.0 || latest > LongestInterval || refresh_rate <= 0.0) {
            interval_count = 0;
            full_rate_frames = 0;
            position = 0.0;
            plan.gap = true;
            return plan;
        }

        // The middle of the last few intervals, so that a single late frame changes nothing.
        intervals[interval_count++ % intervals.size()] = latest;
        auto sorted = intervals;
        const std::size_t used = (std::min)(interval_count, sorted.size());
        std::sort(sorted.begin(), sorted.begin() + used);
        const double interval = sorted[used / 2];

        // Refreshes per frame. Measured times are never exact, so use a whole number when close.
        double refreshes = interval * refresh_rate;
        const double whole = (std::max)(std::round(refreshes), 1.0);
        const bool is_whole = refreshes < whole + WholeRange && refreshes > whole - WholeRange;
        if (is_whole) {
            refreshes = whole;
        }
        if (refreshes <= 1.0) {
            full_rate_frames = (std::min)(full_rate_frames + 1, IdleAfter);
            plan.idle = full_rate_frames >= IdleAfter;
            position = 0.0;
            return plan;
        }
        full_rate_frames = 0;

        plan.count = 0;
        plan.fills_display = refreshes <= limit;
        if (plan.fills_display) {
            // Move on by one refresh at a time. What goes past this frame carries over to the next.
            const double step = 1.0 / refreshes;
            const double snap = step / 4.0;
            position = is_whole ? step : (std::max)(position + step, step * 0.25);
            for (; position < 1.0 + snap && plan.count < limit; position += step) {
                plan.phases[plan.count++] =
                    position > 1.0 - snap ? 1.0f : static_cast<float>(position);
            }
            if (plan.count == 0) {
                plan.phases[plan.count++] = 1.0f;
                position = 0.0;
            } else {
                position = std::clamp(position - step - 1.0, -step * 0.75, snap);
            }
        } else {
            for (; plan.count < limit; ++plan.count) {
                plan.phases[plan.count] =
                    static_cast<float>(plan.count + 1) / static_cast<float>(limit);
            }
            position = 0.0;
        }

        const double spacing = plan.fills_display ? 1.0 / refresh_rate : interval / limit;
        plan.spacing = std::chrono::duration_cast<Clock::duration>(Seconds{spacing});
        return plan;
    }

    /// Decides when to show the pictures of a plan.
    /// @param ready When the graphics card finished the frame, so that they can be shown.
    void Schedule(Plan& plan, Clock::time_point ready) {
        if (plan.count == 1 && plan.spacing == Clock::duration{}) {
            // Nothing is drawn, so there is nothing to keep in step with.
            plan.first = last_shown = ready;
            spares.fill({});
            return;
        }
        // Stay behind the pictures that are still waiting to be shown, but never by more than one.
        const auto due = std::clamp(last_shown + plan.spacing, ready, ready + plan.spacing);
        // A frame that was late once pushes back all that follow. When each of the last frames had
        // time to spare, that is only delay, so win it back in steps that are too small to see.
        spares[spare_index++ % spares.size()] = due - ready;
        const auto spare = *std::min_element(spares.begin(), spares.end());
        plan.first = due - (spare > SmallestSpare ? spare / 8 : Clock::duration{});
        last_shown = plan.first + plan.spacing * (plan.count - 1);
    }

private:
    /// Below 8 frames per second there is too much change to draw anything sensible.
    static constexpr double LongestInterval = 0.125;
    static constexpr double WholeRange = 0.06;
    static constexpr std::uint32_t IdleAfter = 60;
    static constexpr Clock::duration SmallestSpare = std::chrono::milliseconds{1};

    Clock::time_point last_arrival{};
    Clock::time_point last_shown{};
    std::array<double, 9> intervals{};
    std::size_t interval_count{};
    /// How long the last frames were ready before their first picture was due.
    std::array<Clock::duration, 16> spares{};
    std::size_t spare_index{};
    /// Place of the last picture relative to the last frame, in frames.
    double position{};
    std::uint32_t full_rate_frames{};
};

/// Notices when pictures pile up in front of a display that shows each of them for one refresh.
/// A game that runs a little faster than the display fills the queue in time, and from then on
/// everything is shown later than it has to be.
class RLMotionBacklog {
public:
    /// Call once per frame. Returns true when the next frame should show one picture less.
    /// @param taken Time from the end of the frame until its last picture was handed over, which
    /// takes long when there is no room in the queue.
    /// @param refresh Time between two refreshes of the display.
    /// @param count Pictures shown for this frame.
    /// @param images Images of the swapchain. One is on the screen, the others can wait.
    bool Add(std::chrono::duration<double> taken, std::chrono::duration<double> refresh,
             std::uint32_t count, std::size_t images) {
        const double waiting = static_cast<double>(images) - 1.0;
        // The last picture is shown this many refreshes after the frame was finished. It has to be
        // as many as there are pictures.
        const double shown_after = taken / refresh + waiting;
        const bool late = taken > refresh * 0.25 && shown_after > count + Margin;
        late_frames = late ? late_frames + 1 : 0;
        if (late_frames < Patience) {
            return false;
        }
        late_frames = 0;
        return true;
    }

    void Reset() {
        late_frames = 0;
    }

private:
    static constexpr double Margin = 0.75;
    static constexpr std::uint32_t Patience = 8;

    std::uint32_t late_frames{};
};

} // namespace Vulkan
