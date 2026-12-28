// SPDX-License-Identifier: GPL-3.0-or-later

#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "common/rl_metrics.h"

using namespace RL::XRay;

namespace {
/// A 10 ms frame in which nothing is maxed out.
RL::Frame CalmFrame() {
    RL::Frame frame{0, 10, 0, 0};
    auto& parts = frame.xray.parts_ms;
    parts = {5, 9, 9, 9, 4, 3, 0, 6, 0};
    frame.xray.gpu_busy_ms = 5;
    frame.xray.cpu_known = frame.xray.worker_known = frame.xray.gpu_known = true;
    return frame;
}

double& At(RL::Frame& frame, Part part) {
    return frame.xray.parts_ms[static_cast<std::size_t>(part)];
}
} // namespace

TEST_CASE("RL-Monitor: graphics card time", "[common]") {
    constexpr u64 full = ~u64{0};
    constexpr u64 bits36 = (u64{1} << 36) - 1;
    REQUIRE(NewBusyTicks(100, 150, 90, full) == 50);  // after a pause
    REQUIRE(NewBusyTicks(100, 150, 120, full) == 30); // overlaps the last one
    REQUIRE(NewBusyTicks(100, 150, 150, full) == 0);  // inside the last one
    REQUIRE(NewBusyTicks(bits36 - 9, 10, bits36 - 19, bits36) == 20); // wraps while busy
    REQUIRE(NewBusyTicks(5, 25, bits36 - 9, bits36) == 20);           // wraps during a pause
    REQUIRE(NewBusyTicks(bits36 - 9, 10, bits36, bits36) == 11);      // wraps and overlaps
}

TEST_CASE("RL-Monitor: what limits the frame rate", "[common]") {
    const auto limit = [](const RL::Frame& frame) {
        const std::vector<RL::Frame> frames(60, frame);
        return Analyze(std::span<const RL::Frame>{frames}).limit;
    };
    auto frame = CalmFrame();
    REQUIRE(limit(frame) == Limit::None);
    At(frame, Part::WorkerBuild) = 3;
    REQUIRE(limit(frame) == Limit::Shaders);
    frame.xray.gpu_busy_ms = 9.9;
    REQUIRE(limit(frame) == Limit::GraphicsCard);
}

TEST_CASE("RL-Monitor: cause of a hitch", "[common]") {
    const std::vector<RL::Frame> usual(60, CalmFrame());
    const auto cause = [&](const RL::Frame& frame) {
        return HitchCause(frame, std::span<const RL::Frame>{usual});
    };
    REQUIRE(cause(CalmFrame()) == Limit::Unknown);

    // Every part waited for the whole 40 ms delay, except the one that caused it.
    auto waiting = CalmFrame();
    waiting.interval_ms += 40;
    for (std::size_t core = 0; core < NUM_CORES; ++core) {
        waiting.xray.parts_ms[core] += 40;
    }
    At(waiting, Part::RenderIdle) += 40;
    At(waiting, Part::WorkerIdle) += 40;
    REQUIRE(cause(waiting) == Limit::None);

    auto frame = waiting;
    frame.xray.parts_ms[2] -= 40;
    REQUIRE(cause(frame) == Limit::GameCpu);
    frame = waiting;
    At(frame, Part::RenderIdle) -= 40;
    REQUIRE(cause(frame) == Limit::RenderThread);
    frame = waiting;
    At(frame, Part::WorkerIdle) -= 40;
    REQUIRE(cause(frame) == Limit::Worker);
    At(frame, Part::WorkerBuild) += 30;
    REQUIRE(cause(frame) == Limit::Shaders);
    frame = waiting;
    frame.xray.gpu_busy_ms += 38;
    REQUIRE(cause(frame) == Limit::GraphicsCard);
    frame.xray.gpu_known = false;
    REQUIRE(cause(frame) == Limit::None);
}
