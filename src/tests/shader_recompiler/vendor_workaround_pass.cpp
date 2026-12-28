// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/modifiers.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/frontend/ir/value.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/stage.h"

namespace {

using namespace Shader;
using namespace Shader::IR;

constexpr u32 GATHER_DESC = 0;
constexpr u32 SAMPLE_DESC = 1;

TextureInstInfo Color2DInfo(bool is_depth = false) {
    TextureInstInfo info{};
    info.type.Assign(TextureType::Color2D);
    info.is_depth.Assign(is_depth ? 1U : 0U);
    info.gather_component.Assign(0U);
    return info;
}

struct Fixture {
    ObjectPool<Inst> inst_pool;
    ObjectPool<Block> block_pool;
    Program program{};

    Block* MakeBlock(Stage stage) {
        program.stage = stage;
        Block* block{block_pool.Create(inst_pool)};
        program.blocks.push_back(block);
        program.post_order_blocks.push_back(block);
        return block;
    }
};

Inst* EmitGather(Block& block, u32 desc, const Value& coords, const Value& offset,
                 bool is_depth = false) {
    const TextureInstInfo info{Color2DInfo(is_depth)};
    return &*block.PrependNewInst(
        block.end(), Opcode::ImageGather,
        {Value{desc}, coords, offset, Value{u32{0}}}, info.raw);
}

void EmitSample(Block& block, u32 desc, const Value& coords, const Value& offset,
                bool is_depth = false) {
    const TextureInstInfo info{Color2DInfo(is_depth)};
    block.PrependNewInst(block.end(), Opcode::ImageSampleImplicitLod,
                         {Value{desc}, coords, offset, Value{u32{0}}}, info.raw);
}

size_t CountOpcode(Block& block, Opcode op) {
    size_t count{};
    for (Inst& inst : block.Instructions()) {
        if (inst.GetOpcode() == op) {
            ++count;
        }
    }
    return count;
}

/// Builds the positive-case pairing: 4 gathers on desc 0 (the 4th sharing
/// coordinates with the desc 1 gather through a separate composite), 1 gather
/// on desc 1 and 4 samples on desc 1. Returns the extract consuming g1.
Inst* BuildPairedProgram(Fixture& fix, Block& block, Stage stage = Stage::Fragment,
                         size_t num_desc0_gathers = 4, size_t num_desc1_samples = 4,
                         bool mismatched_coords = false, bool is_depth = false) {
    fix.program.stage = stage;
    IREmitter ir{block};
    const F32 u{ir.Imm32(0.5f)};
    const F32 v{ir.Imm32(0.25f)};
    const F32 v_other{ir.Imm32(0.75f)};
    const Value offset{ir.Imm32(u32{0})};
    const Value coords0{ir.CompositeConstruct(u, v)};
    // Three unrelated gathers on desc 0 to satisfy the gather count
    for (size_t i = 0; i + 1 < num_desc0_gathers; ++i) {
        const F32 ou{ir.Imm32(0.1f + 0.1f * static_cast<f32>(i))};
        const F32 ov{ir.Imm32(0.6f)};
        const Value other_coords{ir.CompositeConstruct(ou, ov)};
        EmitGather(block, GATHER_DESC, other_coords, offset, is_depth);
    }
    // The 4th gather on desc 0 shares (u, v) with the desc 1 gather
    EmitGather(block, GATHER_DESC, coords0, offset, is_depth);
    // The desc 1 gather uses a *separate* composite over the same values
    const Value coords1{
        mismatched_coords ? ir.CompositeConstruct(u, v_other) : ir.CompositeConstruct(u, v)};
    Inst* const g1{EmitGather(block, SAMPLE_DESC, coords1, offset, is_depth)};
    for (size_t i = 0; i < num_desc1_samples; ++i) {
        const Value sample_coords{ir.CompositeConstruct(u, v)};
        EmitSample(block, SAMPLE_DESC, sample_coords, offset, is_depth);
    }
    // Downstream consumers
    const Value extract{ir.CompositeExtract(Value{g1}, 0)};
    const F32 consumer{ir.FPAdd(IR::F32{extract}, ir.Imm32(1.0f))};
    (void)consumer;
    for (Inst& inst : block.Instructions()) {
        if (inst.GetOpcode() == Opcode::ImageSampleImplicitLod) {
            const Value sample_extract{ir.CompositeExtract(Value{&inst}, 0)};
            (void)sample_extract;
        }
    }
    return &*block.PrependNewInst(block.end(), Opcode::CompositeExtractF32x4,
                                  {Value{g1}, Value{u32{0}}});
}

} // Anonymous namespace

TEST_CASE("PairedDepthGatherWorkaround rewrites saturated paired gather",
          "[shader_recompiler]") {
    Fixture fix;
    Block& block{*fix.MakeBlock(Stage::Fragment)};
    Inst* const downstream{BuildPairedProgram(fix, block, Stage::Fragment)};

    REQUIRE_NOTHROW(Optimization::VendorWorkaroundPass(fix.program));
    REQUIRE_NOTHROW(Optimization::VerificationPass(fix.program));

    // The downstream consumer of g1 must now read from a composite of selects
    REQUIRE(downstream->NumArgs() >= 1);
    const Value use{downstream->Arg(0)};
    REQUIRE(!use.IsImmediate());
    Inst* const composite{use.TryInstRecursive()};
    REQUIRE(composite->GetOpcode() == Opcode::CompositeConstructF32x4);
    for (size_t i = 0; i < 4; ++i) {
        const Value arg{composite->Arg(i)};
        REQUIRE(!arg.IsImmediate());
        REQUIRE(arg.Inst()->GetOpcode() == Opcode::SelectF32);
    }
    REQUIRE(CountOpcode(block, Opcode::SelectF32) == 4);
    REQUIRE(CountOpcode(block, Opcode::FPOrdEqual32) > 0);
    REQUIRE(CountOpcode(block, Opcode::FPOrdLessThan32) > 0);

    // All 4 samples on desc 1 remain untouched
    size_t samples{};
    for (Inst& inst : block.Instructions()) {
        if (inst.GetOpcode() == Opcode::ImageSampleImplicitLod) {
            REQUIRE(inst.Arg(0).IsImmediate());
            REQUIRE(inst.Arg(0).U32() == SAMPLE_DESC);
            ++samples;
        }
    }
    REQUIRE(samples == 4);
}

TEST_CASE("PairedDepthGatherWorkaround ignores mismatched coordinates", "[shader_recompiler]") {
    Fixture fix;
    Block& block{*fix.MakeBlock(Stage::Fragment)};
    BuildPairedProgram(fix, block, Stage::Fragment, 4, 4, true);
    REQUIRE_NOTHROW(Optimization::VendorWorkaroundPass(fix.program));
    REQUIRE_NOTHROW(Optimization::VerificationPass(fix.program));
    REQUIRE(CountOpcode(block, Opcode::SelectF32) == 0);
}

TEST_CASE("PairedDepthGatherWorkaround ignores insufficient samples", "[shader_recompiler]") {
    Fixture fix;
    Block& block{*fix.MakeBlock(Stage::Fragment)};
    BuildPairedProgram(fix, block, Stage::Fragment, 4, 3);
    REQUIRE_NOTHROW(Optimization::VendorWorkaroundPass(fix.program));
    REQUIRE_NOTHROW(Optimization::VerificationPass(fix.program));
    REQUIRE(CountOpcode(block, Opcode::SelectF32) == 0);
}

TEST_CASE("PairedDepthGatherWorkaround ignores insufficient gathers", "[shader_recompiler]") {
    Fixture fix;
    Block& block{*fix.MakeBlock(Stage::Fragment)};
    BuildPairedProgram(fix, block, Stage::Fragment, 1, 4);
    REQUIRE_NOTHROW(Optimization::VendorWorkaroundPass(fix.program));
    REQUIRE_NOTHROW(Optimization::VerificationPass(fix.program));
    REQUIRE(CountOpcode(block, Opcode::SelectF32) == 0);
}

TEST_CASE("PairedDepthGatherWorkaround ignores non-fragment stages", "[shader_recompiler]") {
    Fixture fix;
    Block& block{*fix.MakeBlock(Stage::VertexB)};
    BuildPairedProgram(fix, block, Stage::VertexB);
    REQUIRE_NOTHROW(Optimization::VendorWorkaroundPass(fix.program));
    REQUIRE_NOTHROW(Optimization::VerificationPass(fix.program));
    REQUIRE(CountOpcode(block, Opcode::SelectF32) == 0);
}

TEST_CASE("PairedDepthGatherWorkaround ignores depth textures", "[shader_recompiler]") {
    Fixture fix;
    Block& block{*fix.MakeBlock(Stage::Fragment)};
    BuildPairedProgram(fix, block, Stage::Fragment, 4, 4, false, true);
    REQUIRE_NOTHROW(Optimization::VendorWorkaroundPass(fix.program));
    REQUIRE_NOTHROW(Optimization::VerificationPass(fix.program));
    REQUIRE(CountOpcode(block, Opcode::SelectF32) == 0);
}