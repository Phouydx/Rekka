// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Games choose the parameters of graphics macros, so no value may make the emulator read or write
// outside of its own tables.

#include <array>
#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "core/core.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/host1x/host1x.h"
#include "video_core/macro.h"
#include "video_core/memory_manager.h"

namespace {

/// The memory managers read the size of the console's memory, which only exists after this.
struct ReadySystem : Core::System {
    ReadySystem() {
        Initialize();
    }
};

/// Too big for the stack.
struct Engine {
    ReadySystem system;
    Tegra::Host1x::Host1x host1x{system};
    Tegra::MemoryManager memory{system, host1x.memory_manager};
    std::unique_ptr<Tegra::Engines::Maxwell3D> maxwell3d =
        std::make_unique<Tegra::Engines::Maxwell3D>(memory);
};

} // namespace

TEST_CASE("Macros: BindShader ignores a shader that does not exist", "[video_core]") {
    const auto engine_owner = std::make_unique<Engine>();
    Engine& engine = *engine_owner;
    auto& regs = engine.maxwell3d->regs;
    const auto before = std::make_unique<Tegra::Engines::Maxwell3D::Regs>(regs);
    const std::array<u32, 5> parameters{0x7FFF'0000, 1, 2, 0, 0};
    Tegra::HLE_BindShader{}.Execute(engine.system, *engine.maxwell3d, parameters, 0);
    CHECK(regs.shadow_scratch == before->shadow_scratch);
}

TEST_CASE("Macros: BindShader binds nothing to a stage that does not exist", "[video_core]") {
    const auto engine_owner = std::make_unique<Engine>();
    Engine& engine = *engine_owner;
    const std::array<u32, 5> parameters{1, 1, 2, 0x7F, 0};
    Tegra::HLE_BindShader{}.Execute(engine.system, *engine.maxwell3d, parameters, 0);
    CHECK(engine.maxwell3d->regs.pipelines[1].offset == 2);
    CHECK(engine.maxwell3d->regs.const_buffer.size == 0);
}

TEST_CASE("Macros: constant buffer selection ignores a slot that does not exist", "[video_core]") {
    const auto engine_owner = std::make_unique<Engine>();
    Engine& engine = *engine_owner;
    const std::array<u32, 1> parameters{0x7FFF'0000};
    Tegra::HLE_D7333D26E0A93EDE{}.Execute(engine.system, *engine.maxwell3d, parameters, 0);
    CHECK(engine.maxwell3d->regs.const_buffer.size == 0);
}

TEST_CASE("Macros: a draw by byte count with a stride of zero draws nothing", "[video_core]") {
    const auto engine_owner = std::make_unique<Engine>();
    Engine& engine = *engine_owner;
    const std::array<u32, 3> parameters{4, 0, 64};
    Tegra::HLE_DrawIndirectByteCount{}.Fallback(engine.system, *engine.maxwell3d, parameters);
    CHECK(engine.maxwell3d->regs.draw_auto_byte_count == 64);
}

TEST_CASE("Macros: a list of draws stops where its parameters end", "[video_core]") {
    const auto engine_owner = std::make_unique<Engine>();
    Engine& engine = *engine_owner;
    // Says it has a million draws, and brings the data of none.
    const std::array<u32, 5> parameters{0, 1'000'000, 4, 0, 1'000'000};
    Tegra::HLE_MultiDrawIndexedIndirectCount{}.Fallback(engine.system, *engine.maxwell3d, parameters);
    CHECK(engine.maxwell3d->regs.vertex_id_base == 0);
}
