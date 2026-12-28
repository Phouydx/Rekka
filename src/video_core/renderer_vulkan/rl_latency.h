// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdint>
#include <utility>

namespace RedLineLatency {

class FrameState {
public:
    void Activate() noexcept {
        if (!latched_failure.load()) {
            consecutive_timeouts.store(0);
            enabled.store(true);
        }
    }

    void Deactivate() noexcept {
        enabled.store(false);
        active_frame_id.store(0);
        consecutive_timeouts.store(0);
    }

    void Fail() noexcept {
        latched_failure.store(true);
        enabled.store(false);
        active_frame_id.store(0);
    }

    void ResetForRecreation() noexcept {
        active_frame_id.store(0);
        consecutive_timeouts.store(0);
        min_valid_frame_id.store(next_present_id.load());
    }

    [[nodiscard]] bool DriverPacing() const noexcept {
        return enabled.load() && !latched_failure.load();
    }

    [[nodiscard]] bool Failed() const noexcept {
        return latched_failure.load();
    }

    [[nodiscard]] std::uint64_t ActiveFrameId() const noexcept {
        return active_frame_id.load();
    }

    [[nodiscard]] bool CanMark(std::uint64_t frame_id) const noexcept {
        return DriverPacing() && frame_id != 0 && frame_id >= min_valid_frame_id.load();
    }

    template <typename SleepFn, typename WaitFn>
    std::uint64_t BeginFrame(SleepFn&& sleep, WaitFn&& wait) {
        if (!DriverPacing()) {
            return 0;
        }
        const std::uint64_t frame_id = next_present_id.fetch_add(1);
        try {
            if (!sleep(frame_id)) {
                Fail();
                return 0;
            }
            if (!wait(frame_id)) {
                if (consecutive_timeouts.fetch_add(1) + 1 >= MaxConsecutiveTimeouts) {
                    Fail();
                }
                return 0;
            }
        } catch (...) {
            Fail();
            throw;
        }
        consecutive_timeouts.store(0);
        active_frame_id.store(frame_id);
        return frame_id;
    }

private:
    static constexpr std::uint32_t MaxConsecutiveTimeouts = 5;

    std::atomic_bool enabled{false};
    std::atomic_bool latched_failure{false};
    std::atomic<std::uint64_t> next_present_id{1};
    std::atomic<std::uint64_t> active_frame_id{0};
    std::atomic<std::uint64_t> min_valid_frame_id{1};
    std::atomic<std::uint32_t> consecutive_timeouts{0};
};

} // namespace RedLineLatency
