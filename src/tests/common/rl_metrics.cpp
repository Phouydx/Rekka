// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "common/rl_metrics.h"

using Catch::Approx;

namespace {
struct EnableScope {
    EnableScope() {
        RL::Enable(true);
    }
    ~EnableScope() {
        RL::Batch batch;
        RL::Drain(batch, true);
    }
};

RL::Frame MetricFrame() {
    RL::Frame frame{0, 20, 512 * 1024 * 1024, 1024 * 1024 * 1024};
    frame.xray.parts_ms = {5, 7, 6, 8, 4, 2, 1, 10, 2};
    frame.xray.gpu_busy_ms = 10;
    frame.xray.pipelines = 3;
    frame.xray.skipped_draws = 4;
    frame.xray.cpu_known = frame.xray.worker_known = frame.xray.gpu_known = true;
    return frame;
}
} // namespace

TEST_CASE("RL-Monitor: per-frame metric values", "[common]") {
    const auto frame = MetricFrame();
    const auto value = [&frame](RL::MonitorMetric metric) {
        return RL::ReadMonitorMetric(frame, metric);
    };

    CHECK(value(RL::MonitorMetric::FrameTime).value == Approx(20.0));
    CHECK(value(RL::MonitorMetric::FrameRate).value == Approx(50.0));
    CHECK(value(RL::MonitorMetric::VramUsed).value == Approx(512.0));
    CHECK(value(RL::MonitorMetric::GpuBusy).value == Approx(50.0));
    CHECK(value(RL::MonitorMetric::GameCpuBusy).value == Approx(75.0));
    CHECK(value(RL::MonitorMetric::RenderThreadBusy).value == Approx(70.0));
    CHECK(value(RL::MonitorMetric::WorkerBusy).value == Approx(40.0));
    CHECK(value(RL::MonitorMetric::ShaderBusy).value == Approx(15.0));
    CHECK(value(RL::MonitorMetric::PipelineBuilds).value == Approx(3.0));
    CHECK(value(RL::MonitorMetric::SkippedDraws).value == Approx(4.0));

    for (const auto metric : {RL::MonitorMetric::FrameTime, RL::MonitorMetric::FrameRate,
                              RL::MonitorMetric::VramUsed, RL::MonitorMetric::GpuBusy,
                              RL::MonitorMetric::GameCpuBusy, RL::MonitorMetric::RenderThreadBusy,
                              RL::MonitorMetric::WorkerBusy, RL::MonitorMetric::ShaderBusy,
                              RL::MonitorMetric::PipelineBuilds, RL::MonitorMetric::SkippedDraws}) {
        CHECK(value(metric).known);
    }
}

TEST_CASE("RL-Monitor: unavailable metrics stay unknown", "[common]") {
    auto frame = MetricFrame();
    frame.interval_ms = 0;

    for (const auto metric :
         {RL::MonitorMetric::FrameTime, RL::MonitorMetric::FrameRate, RL::MonitorMetric::GpuBusy,
          RL::MonitorMetric::GameCpuBusy, RL::MonitorMetric::RenderThreadBusy,
          RL::MonitorMetric::WorkerBusy, RL::MonitorMetric::ShaderBusy}) {
        CHECK_FALSE(RL::ReadMonitorMetric(frame, metric).known);
    }
    CHECK(RL::ReadMonitorMetric(frame, RL::MonitorMetric::VramUsed).known);
    CHECK(RL::ReadMonitorMetric(frame, RL::MonitorMetric::PipelineBuilds).known);

    frame = MetricFrame();
    frame.xray.cpu_known = false;
    frame.xray.worker_known = false;
    frame.xray.gpu_known = false;
    CHECK_FALSE(RL::ReadMonitorMetric(frame, RL::MonitorMetric::GameCpuBusy).known);
    CHECK_FALSE(RL::ReadMonitorMetric(frame, RL::MonitorMetric::WorkerBusy).known);
    CHECK_FALSE(RL::ReadMonitorMetric(frame, RL::MonitorMetric::GpuBusy).known);
}

TEST_CASE("RL-Monitor: frame samples carry their exact clock time", "[common]") {
    using namespace std::chrono_literals;
    constexpr auto start = RL::Clock::time_point{} + 1h;
    const EnableScope enable;
    RL::Tick(start);
    RL::Tick(start + 16ms);
    const auto batch = RL::Drain();
    REQUIRE(batch.frames.size() == 1);
    CHECK(batch.frames[0].interval_ms == Approx(16.0));
    CHECK(batch.frames[0].clock_ns ==
          std::chrono::duration_cast<std::chrono::nanoseconds>((start + 16ms).time_since_epoch())
              .count());
}

TEST_CASE("RL-Monitor: reusable drain does not keep stale frames", "[common]") {
    using namespace std::chrono_literals;
    constexpr auto start = RL::Clock::time_point{} + 2h;
    const EnableScope enable;
    RL::Tick(start);
    RL::Tick(start + 16ms);
    RL::Batch batch;
    RL::Drain(batch);
    REQUIRE(batch.frames.size() == 1);

    RL::Tick(start + 32ms);
    RL::Drain(batch);
    REQUIRE(batch.frames.size() == 1);
    CHECK(batch.frames[0].interval_ms == Approx(16.0));
    CHECK(batch.frames[0].elapsed_ms == Approx(32.0));
}

TEST_CASE("RLMetrics: Video memory warning comes once and only when it stays full", "[common]") {
    RL::MemoryWatch watch;
    CHECK_FALSE(watch.Update(100, 0));
    CHECK_FALSE(watch.Update(960, 1000));
    CHECK_FALSE(watch.Update(960, 1000));
    CHECK_FALSE(watch.Update(500, 1000));
    CHECK_FALSE(watch.Update(960, 1000));
    CHECK_FALSE(watch.Update(960, 1000));
    CHECK(watch.Update(960, 1000));
    CHECK_FALSE(watch.Update(960, 1000));
}
