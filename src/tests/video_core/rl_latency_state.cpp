// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <stdexcept>

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/rl_latency.h"

TEST_CASE("RedLineLatency::FrameState allows overlapping in-flight frame IDs", "[video_core]") {
    RedLineLatency::FrameState state;
    state.Activate();
    const std::uint64_t id1 = state.BeginFrame([](std::uint64_t) { return true; },
                                               [](std::uint64_t) { return true; });
    const std::uint64_t id2 = state.BeginFrame([](std::uint64_t) { return true; },
                                               [](std::uint64_t) { return true; });
    REQUIRE(id1 == 1);
    REQUIRE(id2 == 2);
    REQUIRE(state.CanMark(id1));
    REQUIRE(state.CanMark(id2));
    REQUIRE_FALSE(state.CanMark(0));
    REQUIRE(state.ActiveFrameId() == id2);
}

TEST_CASE("RedLineLatency::FrameState invalidates pre-recreation frame IDs", "[video_core]") {
    RedLineLatency::FrameState state;
    state.Activate();
    const std::uint64_t id1 = state.BeginFrame([](std::uint64_t) { return true; },
                                               [](std::uint64_t) { return true; });
    state.ResetForRecreation();
    REQUIRE_FALSE(state.CanMark(id1));
    const std::uint64_t id2 = state.BeginFrame([](std::uint64_t) { return true; },
                                               [](std::uint64_t) { return true; });
    REQUIRE(state.CanMark(id2));
    REQUIRE_FALSE(state.CanMark(id1));
}

TEST_CASE("RedLineLatency::FrameState tolerates transient wait timeouts before failing",
          "[video_core]") {
    RedLineLatency::FrameState state;
    state.Activate();
    for (int i = 0; i < 4; ++i) {
        REQUIRE(state.BeginFrame([](std::uint64_t) { return true; },
                                 [](std::uint64_t) { return false; }) == 0);
        REQUIRE_FALSE(state.Failed());
        REQUIRE(state.DriverPacing());
    }
    REQUIRE(state.BeginFrame([](std::uint64_t) { return true; },
                             [](std::uint64_t) { return true; }) != 0);
    for (int i = 0; i < 4; ++i) {
        REQUIRE(state.BeginFrame([](std::uint64_t) { return true; },
                                 [](std::uint64_t) { return false; }) == 0);
        REQUIRE(state.DriverPacing());
    }
    REQUIRE(state.BeginFrame([](std::uint64_t) { return true; },
                             [](std::uint64_t) { return false; }) == 0);
    REQUIRE(state.Failed());
    REQUIRE_FALSE(state.DriverPacing());
}

TEST_CASE("RedLineLatency::FrameState latches failure on sleep error or exception", "[video_core]") {
    {
        RedLineLatency::FrameState state;
        state.Activate();
        REQUIRE(state.BeginFrame([](std::uint64_t) { return false; },
                                 [](std::uint64_t) { return true; }) == 0);
        REQUIRE(state.Failed());
    }
    {
        RedLineLatency::FrameState state;
        state.Activate();
        REQUIRE_THROWS(state.BeginFrame(
            [](std::uint64_t) -> bool { throw std::runtime_error{"sleep error"}; },
            [](std::uint64_t) { return true; }));
        REQUIRE(state.Failed());
    }
}
