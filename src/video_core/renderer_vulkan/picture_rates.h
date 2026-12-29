// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <cmath>
#include <deque>
#include <utility>

#include "common/common_types.h"

namespace Vulkan {

/// Measures how many frames the game makes, and how many pictures the display gets with the ones
/// frame generation adds.
class PictureRates {
public:
    using Clock = std::chrono::steady_clock;

    struct Rates {
        u32 real;  ///< Frames from the game per second
        u32 shown; ///< Pictures handed to the display per second

        bool operator==(const Rates&) const = default;
    };

    /// Call for every new frame of the game that gets to the display.
    void CountFrame(Clock::time_point now) {
        if (frames.IsStale(now)) {
            // After a pause or a loading screen, start over instead of averaging it in.
            Reset();
            next_update = now + UpdateInterval;
        }
        frames.Add(now);
    }

    /// Call for every picture that is handed to the display.
    void CountPicture(Clock::time_point now) {
        pictures.Add(now);
    }

    /// Returns true when the numbers to show have changed. They hold still long enough to read.
    bool Update(Clock::time_point now) {
        if (now < next_update) {
            return false;
        }
        next_update = now + UpdateInterval;
        const Rates next{frames.PerSecond(now), pictures.PerSecond(now)};
        return std::exchange(current, next) != next || !std::exchange(updated, true);
    }

    [[nodiscard]] Rates Current() const {
        return current;
    }

    void Reset() {
        *this = {};
    }

private:
    static constexpr Clock::duration UpdateInterval = std::chrono::milliseconds{500};

    class Window {
    public:
        void Add(Clock::time_point now) {
            Trim(now);
            times.push_back(now);
        }

        [[nodiscard]] bool IsStale(Clock::time_point now) const {
            return times.empty() || now - times.back() > std::chrono::seconds{2};
        }

        [[nodiscard]] u32 PerSecond(Clock::time_point now) {
            Trim(now);
            if (times.size() < 2 || times.back() == times.front()) {
                return 0;
            }
            // The time between the first and the last one, so that a rate that does not divide the
            // window evenly does not jump up and down.
            const std::chrono::duration<double> span = times.back() - times.front();
            return static_cast<u32>(
                std::lround(static_cast<double>(times.size() - 1) / span.count()));
        }

    private:
        void Trim(Clock::time_point now) {
            while (!times.empty() && now - times.front() > std::chrono::seconds{1}) {
                times.pop_front();
            }
        }

        std::deque<Clock::time_point> times;
    };

    Window frames;
    Window pictures;
    Rates current{};
    Clock::time_point next_update{};
    bool updated{};
};

} // namespace Vulkan
