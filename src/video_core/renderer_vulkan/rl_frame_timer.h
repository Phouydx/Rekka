// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

#include "common/common_types.h"
#include "common/polyfill_thread.h"

namespace Core::Frontend {
class EmuWindow;
}

namespace Vulkan {

class Scheduler;

/// Notes when the graphics card has finished each game frame and when the monitor refreshes, for the
/// lag meter and for lining the two up in low latency mode.
class RLFrameTimer {
public:
    explicit RLFrameTimer(Scheduler& scheduler, Core::Frontend::EmuWindow& window);
    ~RLFrameTimer();

    /// Call when a frame's last commands are sent. queued_at_ns is zero for a repeated frame.
    void Submitted(u64 tick, s64 queued_at_ns);

private:
    void FrameThread(std::stop_token token);
    void DisplayThread(std::stop_token token);

    Scheduler& scheduler;
    Core::Frontend::EmuWindow& window;
    std::mutex mutex;
    std::condition_variable_any cv;
    std::deque<std::pair<u64, s64>> frames;
    bool device_lost{};
    std::jthread frame_thread;
    std::jthread display_thread;
};

} // namespace Vulkan
