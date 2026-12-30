// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <unordered_map>
#include <utility>
#include <vector>

#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/modifiers.h"
#include "shader_recompiler/frontend/ir/value.h"
#include "shader_recompiler/ir_opt/passes.h"

namespace Shader::Optimization {

namespace {
void AddingByteSwapsWorkaround(IR::Block& block, IR::Inst& inst) {
    /*
     * Workaround for an NVIDIA bug seen in Super Mario RPG
     *
     * We are looking for this pattern:
     *   %lhs_bfe = BitFieldUExtract %factor_a, #0, #16
     *   %lhs_mul = IMul32 %lhs_bfe, %factor_b           // potentially optional?
     *   %lhs_shl = ShiftLeftLogical32 %lhs_mul, #16
     *   %rhs_bfe = BitFieldUExtract %factor_a, #16, #16
     *   %result  = IAdd32 %lhs_shl, %rhs_bfe
     *
     * And replacing the IAdd32 with a BitwiseOr32
     *   %result  = BitwiseOr32 %lhs_shl, %rhs_bfe
     *
     */
    IR::Inst* const lhs_shl{inst.Arg(0).TryInstRecursive()};
    IR::Inst* const rhs_bfe{inst.Arg(1).TryInstRecursive()};
    if (!lhs_shl || !rhs_bfe) {
        return;
    }
    if (lhs_shl->GetOpcode() != IR::Opcode::ShiftLeftLogical32 ||
        lhs_shl->Arg(1) != IR::Value{16U}) {
        return;
    }
    if (rhs_bfe->GetOpcode() != IR::Opcode::BitFieldUExtract || rhs_bfe->Arg(1) != IR::Value{16U} ||
        rhs_bfe->Arg(2) != IR::Value{16U}) {
        return;
    }
    IR::Inst* const lhs_mul{lhs_shl->Arg(0).TryInstRecursive()};
    if (!lhs_mul) {
        return;
    }
    const bool lhs_mul_optional{lhs_mul->GetOpcode() == IR::Opcode::BitFieldUExtract};
    if (lhs_mul->GetOpcode() != IR::Opcode::IMul32 &&
        lhs_mul->GetOpcode() != IR::Opcode::BitFieldUExtract) {
        return;
    }
    IR::Inst* const lhs_bfe{lhs_mul_optional ? lhs_mul : lhs_mul->Arg(0).TryInstRecursive()};
    if (!lhs_bfe) {
        return;
    }
    if (lhs_bfe->GetOpcode() != IR::Opcode::BitFieldUExtract) {
        return;
    }
    if (lhs_bfe->Arg(1) != IR::Value{0U} || lhs_bfe->Arg(2) != IR::Value{16U}) {
        return;
    }
    IR::IREmitter ir{block, IR::Block::InstructionList::s_iterator_to(inst)};
    inst.ReplaceUsesWith(ir.BitwiseOr(IR::U32{inst.Arg(0)}, IR::U32{inst.Arg(1)}));
}

bool SameGatherCoords(const IR::Value& a, const IR::Value& b) {
    if (a == b) {
        return true;
    }
    const IR::Inst* const ca{a.TryInstRecursive()};
    const IR::Inst* const cb{b.TryInstRecursive()};
    if (!ca || !cb) {
        return false;
    }
    if (ca->GetOpcode() != IR::Opcode::CompositeConstructF32x2 ||
        cb->GetOpcode() != IR::Opcode::CompositeConstructF32x2) {
        return false;
    }
    return ca->Arg(0) == cb->Arg(0) && ca->Arg(1) == cb->Arg(1);
}

void PairedDepthGatherWorkaround(IR::Program& program) {
    /*
     * Workaround for paired depth gather replacements seen in TOTK with
     * UltraCam XeGTAO or No-AO mods (e.g. EID 10093).
     *
     * The mod replacement writes a constant 1.0 (or 0.0) to the render target
     * the game later reads with ImageGather to reconstruct geometric normals.
     * When a gather on one descriptor is paired with a heavily sampled color
     * texture on another descriptor at the same coordinates, and the gather
     * result is a saturated or zeroed constant, fall back to the paired
     * gather's values instead.
     */
    if (program.stage != Stage::Fragment) {
        return;
    }
    std::unordered_map<u32, u32> sample_counts;
    for (const IR::Block* const block : program.post_order_blocks) {
        for (const IR::Inst& inst : block->Instructions()) {
            if (inst.GetOpcode() != IR::Opcode::ImageSampleImplicitLod) {
                continue;
            }
            if (!inst.Arg(0).IsImmediate()) {
                continue;
            }
            const auto info{inst.Flags<IR::TextureInstInfo>()};
            if (info.type != TextureType::Color2D || info.is_depth) {
                continue;
            }
            ++sample_counts[inst.Arg(0).U32()];
        }
    }
    for (IR::Block* const block : program.post_order_blocks) {
        std::vector<IR::Inst*> gathers;
        std::unordered_map<u32, u32> gather_counts;
        for (IR::Inst& inst : block->Instructions()) {
            if (inst.GetOpcode() != IR::Opcode::ImageGather) {
                continue;
            }
            if (!inst.Arg(0).IsImmediate()) {
                continue;
            }
            const auto info{inst.Flags<IR::TextureInstInfo>()};
            if (info.type != TextureType::Color2D || info.is_depth ||
                info.gather_component != 0) {
                continue;
            }
            ++gather_counts[inst.Arg(0).U32()];
            gathers.push_back(&inst);
        }
        std::vector<std::pair<IR::Inst*, IR::Inst*>> pairs;
        for (size_t j = 0; j < gathers.size(); ++j) {
            IR::Inst* const g1{gathers[j]};
            const u32 desc1{g1->Arg(0).U32()};
            auto sample_it{sample_counts.find(desc1)};
            if (sample_it == sample_counts.end() || sample_it->second < 4) {
                continue;
            }
            for (size_t i = 0; i < j; ++i) {
                IR::Inst* const g0{gathers[i]};
                const u32 desc0{g0->Arg(0).U32()};
                if (desc0 == desc1) {
                    continue;
                }
                if (gather_counts[desc0] < 2) {
                    continue;
                }
                if (!SameGatherCoords(g0->Arg(1), g1->Arg(1))) {
                    continue;
                }
                if (g0->Arg(2) != g1->Arg(2)) {
                    continue;
                }
                pairs.emplace_back(g0, g1);
                break;
            }
        }
        for (const auto& [g0, g1] : pairs) {
            const auto it{IR::Block::InstructionList::s_iterator_to(*g1)};
            const IR::Value orig_g1{&*block->PrependNewInst(it, *g1)};
            IR::IREmitter ir{*block, it};
            const IR::F32 g1x{ir.CompositeExtract(orig_g1, 0)};
            const IR::F32 g1y{ir.CompositeExtract(orig_g1, 1)};
            const IR::F32 g1z{ir.CompositeExtract(orig_g1, 2)};
            const IR::F32 g1w{ir.CompositeExtract(orig_g1, 3)};
            const IR::F32 g0x{ir.CompositeExtract(IR::Value{g0}, 0)};
            const IR::F32 g0y{ir.CompositeExtract(IR::Value{g0}, 1)};
            const IR::F32 g0z{ir.CompositeExtract(IR::Value{g0}, 2)};
            const IR::F32 g0w{ir.CompositeExtract(IR::Value{g0}, 3)};
            const IR::F32 one{ir.Imm32(1.0f)};
            const IR::F32 zero{ir.Imm32(0.0f)};
            const IR::U1 all_one{ir.LogicalAnd(
                ir.LogicalAnd(ir.FPEqual(g1x, one), ir.FPEqual(g1y, one)),
                ir.LogicalAnd(ir.FPEqual(g1z, one), ir.FPEqual(g1w, one)))};
            const IR::U1 all_zero{ir.LogicalAnd(
                ir.LogicalAnd(ir.FPEqual(g1x, zero), ir.FPEqual(g1y, zero)),
                ir.LogicalAnd(ir.FPEqual(g1z, zero), ir.FPEqual(g1w, zero)))};
            const IR::U1 fallback{
                ir.LogicalAnd(ir.LogicalOr(all_one, all_zero), ir.FPLessThan(g0w, one))};
            const IR::Value fixed{ir.CompositeConstruct(
                ir.Select(fallback, g0x, g1x), ir.Select(fallback, g0y, g1y),
                ir.Select(fallback, g0z, g1z), ir.Select(fallback, g0w, g1w))};
            g1->ReplaceUsesWith(fixed);
        }
    }
}

} // Anonymous namespace

void VendorWorkaroundPass(IR::Program& program) {
    PairedDepthGatherWorkaround(program);
    for (IR::Block* const block : program.post_order_blocks) {
        for (IR::Inst& inst : block->Instructions()) {
            switch (inst.GetOpcode()) {
            case IR::Opcode::IAdd32:
                AddingByteSwapsWorkaround(*block, inst);
                break;
            default:
                break;
            }
        }
    }
}

bool HasBrokenPattern(const IR::Program& program) {
    if (program.stage != Stage::Fragment) {
        return false;
    }
    for (const IR::Block* block : program.post_order_blocks) {
        for (const IR::Inst& inst : block->Instructions()) {
            switch (inst.GetOpcode()) {
            case IR::Opcode::ShuffleIndex:
            case IR::Opcode::ShuffleUp:
            case IR::Opcode::ShuffleDown:
            case IR::Opcode::ShuffleButterfly:
                break;
            default:
                continue;
            }
            const IR::Value shuffle_arg{inst.Arg(0)};
            if (shuffle_arg.IsImmediate()) {
                continue;
            }
            const IR::Inst* bitcast{shuffle_arg.InstRecursive()};
            if (!bitcast || bitcast->GetOpcode() != IR::Opcode::BitCastU32F32) {
                continue;
            }
            const IR::Value bitcast_arg{bitcast->Arg(0)};
            if (bitcast_arg.IsImmediate()) {
                continue;
            }
            const IR::Inst* attribute{bitcast_arg.InstRecursive()};
            if (!attribute || attribute->GetOpcode() != IR::Opcode::GetAttribute) {
                continue;
            }
            const IR::Attribute attr{attribute->Arg(0).Attribute()};
            if (attr == IR::Attribute::PositionX || attr == IR::Attribute::PositionY) {
                return true;
            }
        }
    }
    return false;
}

} // namespace Shader::Optimization
