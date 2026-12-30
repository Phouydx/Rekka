// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <thread>

/// Finds which part of the emulator limits the frame rate. Threads report the time they spend
/// waiting; whatever is left of a frame is work. Waits are always timed, because a thread can be
/// asleep already when RL-Monitor opens. Everything else is off until then.
namespace RL::XRay {

using Clock = std::chrono::steady_clock;

constexpr std::size_t NUM_CORES = 4;

enum class Part : std::size_t {
    Core0Idle,     ///< Emulated CPU core has no game thread to run (one entry per core)
    RenderIdle = NUM_CORES, ///< GPU thread has no commands from the game
    RenderBlocked, ///< GPU thread waits for the graphics card, the worker or presentation
    RenderShader,  ///< GPU thread translates a new shader (this is work, not a wait)
    WorkerIdle,    ///< Vulkan worker has no commands (with several, at least one has none)
    WorkerBuild,   ///< Vulkan worker waits for a pipeline that is still being built
    Count,
};
constexpr std::size_t NUM_PARTS = static_cast<std::size_t>(Part::Count);

namespace Detail {
inline std::atomic_bool enabled{};
inline std::atomic<std::thread::id> render_thread{};

/// Threads that share a timer count shared time once.
struct alignas(64) Timer {
    std::mutex mutex; ///< Protects everything below
    std::int64_t total_ns{};
    std::int64_t since_ns{};
    int depth{};
};
inline std::array<Timer, NUM_PARTS> timers;
inline std::atomic_bool has_worker{};
inline std::atomic<std::int64_t> gpu_busy_ns{};
inline std::atomic<std::uint64_t> pipelines{}, skipped_draws{};

inline std::int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch())
        .count();
}
} // namespace Detail

inline bool Enabled() {
    return Detail::enabled.load(std::memory_order_relaxed);
}

/// Tells whether the renderer has a Vulkan worker. Other renderers have none.
inline void SetHasWorker(bool value) {
    Detail::has_worker.store(value, std::memory_order_relaxed);
}

/// Must be called by the GPU thread before it starts working.
inline void RegisterRenderThread() {
    Detail::render_thread.store(std::this_thread::get_id(), std::memory_order_relaxed);
}

inline bool IsRenderThread() {
    return Detail::render_thread.load(std::memory_order_relaxed) == std::this_thread::get_id();
}

/// Adds the lifetime of this object to a part. Nested scopes of one part are counted once.
class Scope {
public:
    explicit Scope(Part part) : Scope(part, true) {}

    Scope(Part part, bool condition) {
        if (!condition) {
            return;
        }
        timer = &Detail::timers[static_cast<std::size_t>(part)];
        std::scoped_lock lock{timer->mutex};
        if (timer->depth++ == 0) {
            timer->since_ns = Detail::NowNs();
        }
    }

    ~Scope() {
        if (!timer) {
            return;
        }
        std::scoped_lock lock{timer->mutex};
        if (--timer->depth != 0) {
            return;
        }
        timer->total_ns += Detail::NowNs() - timer->since_ns;
    }

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Detail::Timer* timer{};
};

inline Part CoreIdle(std::size_t core) {
    return static_cast<Part>((std::min)(core, NUM_CORES - 1));
}

/// A wait that only matters when the GPU thread is the one waiting.
class RenderWait : public Scope {
public:
    RenderWait() : Scope(Part::RenderBlocked, IsRenderThread()) {}
};

inline void AddGpuBusy(std::int64_t ns) {
    Detail::gpu_busy_ns.fetch_add(ns, std::memory_order_relaxed);
}

/// Returns the ticks from start to end that come after last_end. Submissions finish in order but
/// can overlap, and the counter starts again at zero when it runs out of bits.
constexpr std::uint64_t NewBusyTicks(std::uint64_t start, std::uint64_t end,
                                     std::uint64_t last_end, std::uint64_t mask) {
    return (std::min)((end - start) & mask, (end - last_end) & mask);
}

inline void CountPipeline() {
    if (Enabled()) {
        Detail::pipelines.fetch_add(1, std::memory_order_relaxed);
    }
}

inline void CountSkippedDraw() {
    if (Enabled()) {
        Detail::skipped_draws.fetch_add(1, std::memory_order_relaxed);
    }
}

/// Running totals since the program started.
struct Totals {
    std::array<std::int64_t, NUM_PARTS> parts_ns{};
    std::int64_t gpu_busy_ns{};
    std::uint64_t pipelines{}, skipped_draws{};
};

inline Totals ReadTotals() {
    Totals result;
    for (std::size_t i = 0; i < NUM_PARTS; ++i) {
        auto& timer = Detail::timers[i];
        std::scoped_lock lock{timer.mutex};
        // Include a wait that is still going on, such as a core that never wakes up.
        result.parts_ns[i] =
            timer.total_ns + (timer.depth != 0 ? Detail::NowNs() - timer.since_ns : 0);
    }
    result.gpu_busy_ns = Detail::gpu_busy_ns.load(std::memory_order_relaxed);
    result.pipelines = Detail::pipelines.load(std::memory_order_relaxed);
    result.skipped_draws = Detail::skipped_draws.load(std::memory_order_relaxed);
    return result;
}

/// What happened during one frame.
struct Sample {
    std::array<double, NUM_PARTS> parts_ms{};
    double gpu_busy_ms{};
    std::uint32_t pipelines{}, skipped_draws{};
    /// Whether these parts report anything at all. Without that, zero means unknown.
    bool cpu_known{}, worker_known{}, gpu_known{};
};

inline Sample Difference(const Totals& now, const Totals& before) {
    const auto ms = [](std::int64_t a, std::int64_t b) {
        return static_cast<double>((std::max<std::int64_t>)(0, a - b)) / 1e6;
    };
    Sample result;
    for (std::size_t i = 0; i < NUM_PARTS; ++i) {
        result.parts_ms[i] = ms(now.parts_ns[i], before.parts_ns[i]);
    }
    result.gpu_busy_ms = ms(now.gpu_busy_ns, before.gpu_busy_ns);
    result.pipelines = static_cast<std::uint32_t>(now.pipelines - before.pipelines);
    result.skipped_draws = static_cast<std::uint32_t>(now.skipped_draws - before.skipped_draws);
    // Emulation on a single core never reports an idle core.
    result.cpu_known = std::any_of(now.parts_ns.begin(), now.parts_ns.begin() + NUM_CORES,
                                   [](std::int64_t ns) { return ns > 0; });
    result.worker_known = Detail::has_worker.load(std::memory_order_relaxed);
    result.gpu_known = now.gpu_busy_ns > 0;
    return result;
}

enum class Limit {
    Unknown,      ///< Not enough data
    None,         ///< Nothing is maxed out: a frame rate cap, or parts waiting for each other
    GameCpu,      ///< An emulated CPU core never rests
    RenderThread, ///< Rekka's GPU thread never rests
    Worker,       ///< Rekka's Vulkan worker never rests
    GraphicsCard, ///< The graphics card never rests
    Shaders,      ///< Rekka waits for new shaders
};

/// Load of every part in percent over a group of frames.
struct Load {
    double cpu{}, render{}, worker{}, gpu{}; ///< cpu is the busiest core
    double shaders{};                        ///< Time spent on or waiting for new shaders
    double shader_ms{}, build_ms{};          ///< Totals, not percentages
    std::uint64_t pipelines{}, skipped_draws{};
    bool cpu_known{}, worker_known{}, gpu_known{};
    Limit limit{Limit::Unknown};
};

constexpr double GPU_FULL = 95.0, THREAD_FULL = 92.0, SHADERS_HIGH = 20.0;

inline Limit FindLimit(const Load& load) {
    // A full graphics card makes every other part wait, and some games spin while they wait,
    // so it is checked first.
    if (load.gpu_known && load.gpu >= GPU_FULL) {
        return Limit::GraphicsCard;
    }
    // Other parts look idle or busy only because of this.
    if (load.shaders >= SHADERS_HIGH) {
        return Limit::Shaders;
    }
    double highest = THREAD_FULL;
    Limit result = Limit::None;
    const auto check = [&](double value, Limit limit) {
        if (value >= highest) {
            highest = value;
            result = limit;
        }
    };
    if (load.cpu_known) {
        check(load.cpu, Limit::GameCpu);
    }
    if (load.worker_known) {
        check(load.worker, Limit::Worker);
    }
    check(load.render, Limit::RenderThread);
    return result;
}

/// FrameT needs interval_ms and xray members.
template <typename FrameT>
Load Analyze(std::span<const FrameT> frames) {
    Load load;
    double wall{}, gpu{};
    std::array<double, NUM_PARTS> parts{};
    for (const auto& frame : frames) {
        wall += frame.interval_ms;
        gpu += frame.xray.gpu_busy_ms;
        for (std::size_t i = 0; i < NUM_PARTS; ++i) {
            parts[i] += frame.xray.parts_ms[i];
        }
        load.pipelines += frame.xray.pipelines;
        load.skipped_draws += frame.xray.skipped_draws;
    }
    if (wall <= 0) {
        return load;
    }
    const auto part = [&](Part p) { return parts[static_cast<std::size_t>(p)]; };
    const auto busy = [&](double waited) {
        return std::clamp(100.0 * (wall - waited) / wall, 0.0, 100.0);
    };
    double least_idle = wall;
    for (std::size_t core = 0; core < NUM_CORES; ++core) {
        // Single-core emulation never reports an idle core, so its load is unknown.
        load.cpu_known |= parts[core] > 0;
        least_idle = (std::min)(least_idle, parts[core]);
    }
    load.cpu = load.cpu_known ? busy(least_idle) : 0;
    load.render = busy(part(Part::RenderIdle) + part(Part::RenderBlocked));
    load.worker_known = Detail::has_worker.load(std::memory_order_relaxed);
    load.worker = busy(part(Part::WorkerIdle) + part(Part::WorkerBuild));
    load.gpu_known = gpu > 0;
    load.gpu = std::clamp(100.0 * gpu / wall, 0.0, 100.0);
    load.shader_ms = part(Part::RenderShader);
    load.build_ms = part(Part::WorkerBuild);
    load.shaders = 100.0 * (load.shader_ms + load.build_ms) / wall;
    load.limit = FindLimit(load);
    return load;
}

/// Finds what made one frame slower than the usual frames before it.
template <typename FrameT>
Limit HitchCause(const FrameT& slow, std::span<const FrameT> usual) {
    const double count = static_cast<double>((std::max<std::size_t>)(1, usual.size()));
    const auto extra = [&](auto&& value) {
        double sum{};
        for (const auto& frame : usual) {
            sum += value(frame);
        }
        return value(slow) - sum / count;
    };
    const auto part = [](const FrameT& frame, Part p) {
        return frame.xray.parts_ms[static_cast<std::size_t>(p)];
    };
    const double late = extra([](const FrameT& f) { return f.interval_ms; });
    if (late <= 0) {
        return Limit::Unknown;
    }
    if (extra([&](const FrameT& f) {
            return part(f, Part::RenderShader) + part(f, Part::WorkerBuild);
        }) >= late * 0.4) {
        return Limit::Shaders;
    }
    // Something has to explain most of the delay. The graphics card reports a little late, so its
    // time can be missing here.
    double highest = late * 0.6;
    Limit result = Limit::None;
    const auto check = [&](bool known, double value, Limit limit) {
        if (known && value >= highest) {
            highest = value;
            result = limit;
        }
    };
    check(slow.xray.gpu_known, extra([](const FrameT& f) { return f.xray.gpu_busy_ms; }),
          Limit::GraphicsCard);
    check(slow.xray.cpu_known, extra([](const FrameT& f) {
              const auto& idle = f.xray.parts_ms;
              return f.interval_ms - *std::min_element(idle.begin(), idle.begin() + NUM_CORES);
          }),
          Limit::GameCpu);
    check(slow.xray.worker_known, extra([&](const FrameT& f) {
              return f.interval_ms - part(f, Part::WorkerIdle) - part(f, Part::WorkerBuild);
          }),
          Limit::Worker);
    check(true, extra([&](const FrameT& f) {
              return f.interval_ms - part(f, Part::RenderIdle) - part(f, Part::RenderBlocked);
          }),
          Limit::RenderThread);
    return result;
}

} // namespace RL::XRay
