// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <numeric>
#include <span>
#include <vector>

#include "common/rl_xray.h"

namespace RL {
using Clock = std::chrono::steady_clock;
struct Frame {
    double elapsed_ms, interval_ms;
    std::uint64_t usage_bytes, soft_bytes;
    XRay::Sample xray{};
    std::int64_t clock_ns{};
};

enum class MonitorMetric {
    FrameTime,
    FrameRate,
    VramUsed,
    GpuBusy,
    GameCpuBusy,
    RenderThreadBusy,
    WorkerBusy,
    ShaderBusy,
    PipelineBuilds,
    SkippedDraws,
};

struct MonitorValue {
    double value{};
    bool known{};
};

inline MonitorValue ReadMonitorMetric(const Frame& frame, MonitorMetric metric) {
    const auto percent = [&frame](double busy, bool known = true) {
        if (!known || frame.interval_ms <= 0) {
            return MonitorValue{};
        }
        return MonitorValue{std::clamp(100.0 * busy / frame.interval_ms, 0.0, 100.0), true};
    };
    const auto part = [&frame](XRay::Part part) {
        return frame.xray.parts_ms[static_cast<std::size_t>(part)];
    };
    switch (metric) {
    case MonitorMetric::FrameTime:
        return {frame.interval_ms, frame.interval_ms > 0};
    case MonitorMetric::FrameRate:
        return {frame.interval_ms > 0 ? 1000.0 / frame.interval_ms : 0.0, frame.interval_ms > 0};
    case MonitorMetric::VramUsed:
        return {static_cast<double>(frame.usage_bytes) / (1024 * 1024), true};
    case MonitorMetric::GpuBusy:
        return percent(frame.xray.gpu_busy_ms, frame.xray.gpu_known);
    case MonitorMetric::GameCpuBusy: {
        const auto idle = *std::min_element(frame.xray.parts_ms.begin(),
                                            frame.xray.parts_ms.begin() + XRay::NUM_CORES);
        return percent(frame.interval_ms - idle, frame.xray.cpu_known);
    }
    case MonitorMetric::RenderThreadBusy:
        return percent(frame.interval_ms - part(XRay::Part::RenderIdle) -
                       part(XRay::Part::RenderBlocked));
    case MonitorMetric::WorkerBusy:
        return percent(frame.interval_ms - part(XRay::Part::WorkerIdle) -
                           part(XRay::Part::WorkerBuild),
                       frame.xray.worker_known);
    case MonitorMetric::ShaderBusy:
        return percent(part(XRay::Part::RenderShader) + part(XRay::Part::WorkerBuild));
    case MonitorMetric::PipelineBuilds:
        return {static_cast<double>(frame.xray.pipelines), true};
    case MonitorMetric::SkippedDraws:
        return {static_cast<double>(frame.xray.skipped_draws), true};
    }
    return {};
}
struct Batch {
    std::vector<Frame> frames;
    std::uint64_t dropped{};
};
struct Summary {
    double fps{}, low1{}, low01{};
};
inline Summary Summarize(std::span<const Frame> history) {
    if (history.empty()) {
        return {};
    }
    std::vector<double> ms;
    ms.reserve(history.size());
    for (const auto& frame : history) {
        ms.push_back(frame.interval_ms);
    }
    std::sort(ms.rbegin(), ms.rend());
    // Invert the mean duration of the slowest ceil(n / divisor) frames.
    const auto rate = [&](std::size_t divisor) {
        if (ms.size() < divisor) {
            return 0.0;
        }
        const auto count = (ms.size() + divisor - 1) / divisor;
        return 1000.0 * count / std::accumulate(ms.begin(), ms.begin() + count, 0.0);
    };
    return {rate(1), rate(100), rate(1000)};
}

namespace Detail {
inline std::atomic_bool enabled{};
inline std::mutex mutex;
inline Batch pending;
inline Clock::time_point start, previous;
inline std::uint64_t usage{}, soft{};
inline XRay::Totals xray_before;
} // namespace Detail

inline void Enable(bool active) {
    std::scoped_lock lock{Detail::mutex};
    Detail::enabled = active;
    XRay::Detail::enabled = active;
    Detail::start = Detail::previous = {};
    Detail::usage = Detail::soft = 0;
    Detail::pending = {};
    if (active) {
        Detail::pending.frames.reserve(4096);
    }
}

inline void BreakInterval() {
    std::scoped_lock lock{Detail::mutex};
    Detail::previous = {};
}

inline void PublishMemory(std::uint64_t usage, std::uint64_t soft) {
    if (Detail::enabled.load(std::memory_order_relaxed)) {
        std::scoped_lock lock{Detail::mutex};
        Detail::usage = usage;
        Detail::soft = soft;
    }
}

/// Decides when to warn that the video memory runs out: once, after it was almost full for a while.
class MemoryWatch {
public:
    /// Returns true when it is time to warn. A budget of zero means that it is not known.
    bool Update(std::uint64_t used, std::uint64_t budget) {
        full_readings = budget != 0 && used >= budget / 100 * 95 ? full_readings + 1 : 0;
        if (warned || full_readings < 3) {
            return false;
        }
        warned = true;
        return true;
    }

private:
    int full_readings{};
    bool warned{};
};

/// Set when the video memory was almost full in this game, for the interface to show.
inline std::atomic_bool video_memory_full{};

inline void Tick(Clock::time_point now) {
    using Ms = std::chrono::duration<double, std::milli>;
    std::scoped_lock lock{Detail::mutex};
    if (!Detail::enabled || now <= Detail::previous) {
        return;
    }
    if (Detail::start == Clock::time_point{}) {
        Detail::start = now;
    }
    const auto xray_now = XRay::ReadTotals();
    if (Detail::previous != Clock::time_point{}) {
        if (Detail::pending.frames.size() < 4096) {
            Detail::pending.frames.push_back(
                {Ms(now - Detail::start).count(), Ms(now - Detail::previous).count(), Detail::usage,
                 Detail::soft, XRay::Difference(xray_now, Detail::xray_before),
                 std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch())
                     .count()});
        } else {
            ++Detail::pending.dropped;
        }
    }
    Detail::previous = now;
    Detail::xray_before = xray_now;
}

inline void Tick() {
    if (Detail::enabled.load(std::memory_order_relaxed)) {
        Tick(Clock::now());
    }
}

inline void Drain(Batch& result, bool stop = false) {
    result.frames.clear();
    result.dropped = 0;
    std::scoped_lock lock{Detail::mutex};
    if (stop) {
        Detail::enabled = false;
        XRay::Detail::enabled = false;
    }
    std::swap(result.frames, Detail::pending.frames);
    std::swap(result.dropped, Detail::pending.dropped);
    if (!stop) {
        Detail::pending.frames.reserve(4096);
    }
}

inline Batch Drain(bool stop = false) {
    Batch result;
    Drain(result, stop);
    return result;
}
} // namespace RL
