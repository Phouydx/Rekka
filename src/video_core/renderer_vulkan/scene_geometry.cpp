// SPDX-FileCopyrightText: Copyright 2026 Rekka contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include "common/alignment.h"
#include "common/div_ceil.h"
#include "common/logging.h"
#include "video_core/host_shaders/vulkan_scene_triangles_comp_spv.h"
#include "video_core/renderer_vulkan/scene_geometry.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

namespace Vulkan {

namespace {

/// Enough for the first 1024 draws of a picture. The others are taken to cost the same.
constexpr u32 MAX_QUERIES = 2048;
constexpr u32 NOT_A_NUMBER = 0x7fc00000;
constexpr VkDeviceSize COLLECTED_TRIANGLE_SIZE = 3 * 4 * sizeof(float);
constexpr VkDeviceSize POSITION_SIZE = 3 * sizeof(float);
constexpr VkDeviceSize TRIANGLE_SIZE = 3 * POSITION_SIZE;
constexpr VkAccessFlags BUILD_ACCESS =
    VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;

struct TriangleConstants {
    std::array<float, 12> clip_to_world; ///< By rows of four
    VkDeviceAddress source;
    VkDeviceAddress target;
    u32 first_triangle;
    u32 num_triangles;
};

void Barrier(vk::CommandBuffer cmdbuf, VkPipelineStageFlags source_stage, VkAccessFlags source,
             VkPipelineStageFlags target_stage, VkAccessFlags target) {
    const VkMemoryBarrier barrier{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = source,
        .dstAccessMask = target,
    };
    cmdbuf.PipelineBarrier(source_stage, target_stage, 0, barrier);
}

} // Anonymous namespace

std::optional<CameraRows> MakeCameraRows(const Matrix& matrix) {
    CameraRows result;
    auto& m = result.forward;
    for (size_t i = 0; i < 3; ++i) {
        const size_t row = i == 2 ? 3 : i;
        std::copy_n(matrix.begin() + row * 4, 3, m.begin() + i * 3);
    }
    const auto cofactor = [&m](size_t a, size_t b, size_t c, size_t d) {
        return m[a] * m[d] - m[b] * m[c];
    };
    const double determinant =
        m[0] * cofactor(4, 5, 7, 8) - m[1] * cofactor(3, 5, 6, 8) + m[2] * cofactor(3, 4, 6, 7);
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12) {
        return std::nullopt;
    }
    result.inverse = {cofactor(4, 5, 7, 8),  -cofactor(1, 2, 7, 8), cofactor(1, 2, 4, 5),
                      -cofactor(3, 5, 6, 8), cofactor(0, 2, 6, 8),  -cofactor(0, 2, 3, 5),
                      cofactor(3, 4, 6, 7),  -cofactor(0, 1, 6, 7), cofactor(0, 1, 3, 4)};
    for (double& value : result.inverse) {
        value /= determinant;
    }
    return result;
}

std::array<double, 3> CameraEye(const Matrix& matrix, const CameraRows& rows) {
    std::array<double, 3> eye{};
    const std::array offsets{matrix[3], matrix[7], matrix[15]};
    for (size_t row = 0; row < 3; ++row) {
        for (size_t column = 0; column < 3; ++column) {
            eye[row] -= rows.inverse[row * 3 + column] * offsets[column];
        }
    }
    return eye;
}

SceneGeometry::SceneGeometry(const Device& device_, MemoryAllocator& allocator_,
                             Scheduler& scheduler_, u32 max_triangles_)
    : device{device_}, allocator{allocator_}, scheduler{scheduler_}, max_triangles{max_triangles_} {
    const auto& logical = device.GetLogical();
    collected =
        CreateBuffer(max_triangles * COLLECTED_TRIANGLE_SIZE,
                     VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT |
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    instance = CreateBuffer(sizeof(VkAccelerationStructureInstanceKHR) * slots.size(),
                            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                VK_BUFFER_USAGE_TRANSFER_DST_BIT);

    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(TriangleConstants)};
    pipeline_layout = logical.CreatePipelineLayout({
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .setLayoutCount = 0,
        .pSetLayouts = nullptr,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &range,
    });
    const vk::ShaderModule shader = BuildShader(device, VULKAN_SCENE_TRIANGLES_COMP_SPV);
    pipeline = logical.CreateComputePipeline({
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .stage{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = *shader,
            .pName = "main",
            .pSpecializationInfo = nullptr,
        },
        .layout = *pipeline_layout,
        .basePipelineHandle = nullptr,
        .basePipelineIndex = 0,
    });
    Fill(0, VK_WHOLE_SIZE);
}

SceneGeometry::~SceneGeometry() = default;

vk::Buffer SceneGeometry::CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage) const {
    return allocator.CreateBuffer(
        {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .size = size,
            .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
        },
        MemoryUsage::DeviceLocal);
}

void SceneGeometry::Retire(vk::Buffer&& buffer, vk::AccelerationStructure&& handle) {
    if (buffer) {
        retired.push_back({std::move(buffer), std::move(handle), scheduler.CurrentTick()});
    }
}

void SceneGeometry::Resize(Structure& structure, VkDeviceSize size,
                           VkAccelerationStructureTypeKHR type) {
    if (structure.handle && structure.size >= size) {
        return;
    }
    Retire(std::move(structure.buffer), std::move(structure.handle));
    // Scenes grow and shrink, so leave some room.
    structure.size = Common::AlignUp(size + size / 4, 256);
    structure.buffer =
        CreateBuffer(structure.size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR);
    structure.handle = device.GetLogical().CreateAccelerationStructure({
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .pNext = nullptr,
        .createFlags = 0,
        .buffer = *structure.buffer,
        .offset = 0,
        .size = structure.size,
        .type = type,
        .deviceAddress = 0,
    });
}

void SceneGeometry::Fill(VkDeviceSize offset, VkDeviceSize size) {
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([buffer = *collected, offset, size](vk::CommandBuffer cmdbuf) {
        constexpr VkPipelineStageFlags users = VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT |
                                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                               VK_PIPELINE_STAGE_TRANSFER_BIT;
        Barrier(cmdbuf, users,
                VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        cmdbuf.FillBuffer(buffer, offset, size, NOT_A_NUMBER);
        Barrier(cmdbuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, users,
                VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_SHADER_READ_BIT |
                    VK_ACCESS_TRANSFER_WRITE_BIT);
    });
}

std::optional<SceneGeometry::Range> SceneGeometry::Reserve(u32 num_triangles, bool masked) {
    if (num_triangles == 0 || num_triangles > max_triangles - num_opaque - num_masked) {
        return std::nullopt;
    }
    u32 first;
    if (masked) {
        num_masked += num_triangles;
        first = max_triangles - num_masked;
    } else {
        first = std::exchange(num_opaque, num_opaque + num_triangles);
    }
    Range range{*collected, first * COLLECTED_TRIANGLE_SIZE,
                num_triangles * COLLECTED_TRIANGLE_SIZE};
    ++num_draws;
    if (timing == Timing::Collecting && num_queries < MAX_QUERIES) {
        range.queries = *queries;
        range.first_query = std::exchange(num_queries, num_queries + 2);
    }
    return range;
}

void SceneGeometry::Reset() {
    if (num_opaque != 0) {
        Fill(0, num_opaque * COLLECTED_TRIANGLE_SIZE);
    }
    if (num_masked != 0) {
        Fill((max_triangles - num_masked) * COLLECTED_TRIANGLE_SIZE,
             num_masked * COLLECTED_TRIANGLE_SIZE);
    }
    num_opaque = num_masked = 0;
    num_queries = num_draws = 0;
    ReadTiming();
    StartTiming();
}

std::optional<SceneTriangles> SceneGeometry::Find(u64 stamp) const {
    const auto it = std::ranges::find(slots, stamp, &Slot::stamp);
    return stamp != 0 && it != slots.end() ? std::optional{it->triangles} : std::nullopt;
}

/// Puts the triangles of one slot into a top level structure.
struct SceneGeometry::TopCommands {
    VkAccelerationStructureGeometryKHR instances{};
    VkAccelerationStructureBuildGeometryInfoKHR info{};
    VkAccelerationStructureInstanceKHR instance{};
    VkBuffer instance_buffer{};
    VkDeviceSize instance_offset{};
    VkDeviceSize scratch{};

    void Update(vk::CommandBuffer cmdbuf) const {
        cmdbuf.UpdateBuffer(instance_buffer, instance_offset, sizeof(instance), &instance);
    }
    void Build(vk::CommandBuffer cmdbuf) const {
        constexpr auto build_stage = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        const VkAccelerationStructureBuildRangeInfoKHR one_instance{1, 0, 0, 0};
        cmdbuf.BuildAccelerationStructure(info, &one_instance);
        Barrier(cmdbuf, build_stage, BUILD_ACCESS,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | build_stage,
                VK_ACCESS_SHADER_READ_BIT | BUILD_ACCESS);
    }
};

void SceneGeometry::PrepareTop(TopCommands& c, size_t source_index,
                               const std::array<double, 3>& moved, size_t slot_index) {
    const auto& logical = device.GetLogical();
    auto& slot = slots[slot_index];
    c.instance_buffer = *instance;
    c.instance_offset = slot_index * sizeof(VkAccelerationStructureInstanceKHR);
    c.instances = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .pNext = nullptr,
        .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
        .geometry{.instances{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
            .pNext = nullptr,
            .arrayOfPointers = VK_FALSE,
            .data{.deviceAddress = logical.GetAddress(*instance) + c.instance_offset},
        }},
        .flags = 0,
    };
    c.instance = {
        .transform{{{1, 0, 0, static_cast<float>(moved[0])},
                     {0, 1, 0, static_cast<float>(moved[1])},
                     {0, 0, 1, static_cast<float>(moved[2])}}},
        .instanceCustomIndex = 0,
        .mask = 0xff,
        .instanceShaderBindingTableRecordOffset = 0,
        .flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR,
        .accelerationStructureReference = logical.GetAddress(*slots[source_index].bottom.handle),
    };
    c.info = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .pNext = nullptr,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
        .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .srcAccelerationStructure = VK_NULL_HANDLE,
        .dstAccelerationStructure = VK_NULL_HANDLE,
        .geometryCount = 1,
        .pGeometries = &c.instances,
        .ppGeometries = nullptr,
        .scratchData{},
    };
    static constexpr u32 one = 1;
    const auto sizes = logical.GetAccelerationStructureBuildSizes(c.info, &one);
    Resize(slot.top, sizes.accelerationStructureSize,
           VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR);
    c.info.dstAccelerationStructure = *slot.top.handle;
    c.scratch = sizes.buildScratchSize;
}

VkDeviceAddress SceneGeometry::Scratch(VkDeviceSize size) {
    const VkDeviceSize alignment = (std::max)(device.GetScratchAlignment(), 1u);
    const VkDeviceSize needed = size + alignment;
    if (scratch_size < needed) {
        Retire(std::move(scratch));
        scratch_size = needed + needed / 4;
        scratch = CreateBuffer(scratch_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    }
    return Common::AlignUp(device.GetLogical().GetAddress(*scratch), alignment);
}

void SceneGeometry::StartTiming() {
    if (timing == Timing::Waiting || device.GetTimestampPeriod() <= 0.0f) {
        return;
    }
    if (!queries) {
        queries = device.GetLogical().CreateQueryPool({
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .queryType = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = MAX_QUERIES + 2,
            .pipelineStatistics = 0,
        });
    }
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([pool = *queries](vk::CommandBuffer cmdbuf) {
        cmdbuf.ResetQueryPool(pool, 0, MAX_QUERIES + 2);
    });
    timing = Timing::Collecting;
}

void SceneGeometry::ReadTiming() {
    if (timing != Timing::Waiting || !scheduler.IsFree(timing_tick)) {
        return;
    }
    timing = Timing::Off;
    std::vector<u64> stamps(num_timed * 2 + 2);
    if (device.GetLogical().GetQueryResults(*queries, 0, static_cast<u32>(stamps.size()),
                                            stamps.size() * sizeof(u64), stamps.data(),
                                            sizeof(u64), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
        return;
    }
    const auto took = [&stamps](size_t i) {
        return stamps[i + 1] > stamps[i] ? static_cast<double>(stamps[i + 1] - stamps[i]) : 0.0;
    };
    double draws = 0.0;
    for (size_t i = 0; i < num_timed; ++i) {
        draws += took(i * 2);
    }
    const double now = (draws * untimed_scale + took(num_timed * 2)) *
                       device.GetTimestampPeriod() * 1e-6;
    milliseconds = milliseconds > 0.0 ? milliseconds * 0.8 + now * 0.2 : now;
}

void SceneGeometry::Build(const SceneCamera& camera, u64 stamp) {
    std::erase_if(retired, [this](const Retired& old) { return scheduler.IsFree(old.tick); });
    const auto rows = MakeCameraRows(camera.world_to_clip);
    if (!rows || !HasTriangles()) {
        return;
    }
    const auto& logical = device.GetLogical();
    const size_t slot_index = std::exchange(next_slot, (next_slot + 1) % slots.size());
    auto& slot = slots[slot_index];
    slot.stamp = 0;

    // The masked triangles are moved right behind the opaque ones.
    const u32 num_triangles = num_opaque + num_masked;
    if (slot.positions_size < num_triangles * TRIANGLE_SIZE) {
        Retire(std::move(slot.positions));
        slot.positions_size =
            (std::min<VkDeviceSize>)(num_triangles + num_triangles / 4 + 1024, max_triangles) *
            TRIANGLE_SIZE;
        slot.positions =
            CreateBuffer(slot.positions_size,
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                             VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
    }
    const VkDeviceAddress positions = logical.GetAddress(*slot.positions);

    struct Commands {
        std::array<TriangleConstants, 2> constants{};
        std::array<VkAccelerationStructureGeometryKHR, 2> triangles{};
        std::array<VkAccelerationStructureBuildRangeInfoKHR, 2> ranges{};
        VkAccelerationStructureBuildGeometryInfoKHR bottom{};
        TopCommands top{};
        VkPipeline pipeline{};
        VkPipelineLayout layout{};
    };
    auto commands = std::make_shared<Commands>();
    auto& c = *commands;
    c.pipeline = *pipeline;
    c.layout = *pipeline_layout;

    const std::array counts{num_opaque, num_masked};
    const std::array sources{0u, max_triangles - num_masked};
    const VkDeviceAddress collected_address = logical.GetAddress(*collected);
    for (size_t i = 0; i < 2; ++i) {
        const u32 first = i == 0 ? 0 : num_opaque;
        auto& constants = c.constants[i];
        for (size_t row = 0; row < 3; ++row) {
            for (size_t column = 0; column < 3; ++column) {
                constants.clip_to_world[row * 4 + column] =
                    static_cast<float>(rows->inverse[row * 3 + column]);
            }
        }
        // Both lists are numbered from their own start.
        constants.source = collected_address + sources[i] * COLLECTED_TRIANGLE_SIZE;
        constants.target = positions + first * TRIANGLE_SIZE;
        constants.num_triangles = counts[i];
        c.triangles[i] = {
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
            .pNext = nullptr,
            .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
            .geometry{.triangles{
                .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
                .pNext = nullptr,
                .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
                .vertexData{.deviceAddress = positions + first * TRIANGLE_SIZE},
                .vertexStride = POSITION_SIZE,
                .maxVertex = (std::max)(counts[i], 1u) * 3 - 1,
                .indexType = VK_INDEX_TYPE_NONE_KHR,
                .indexData{},
                .transformData{},
            }},
            .flags = i == 0
                         ? VkGeometryFlagsKHR{VK_GEOMETRY_OPAQUE_BIT_KHR}
                         : VkGeometryFlagsKHR{VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR},
        };
        c.ranges[i] = {counts[i], 0, 0, 0};
    }
    c.bottom = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .pNext = nullptr,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .srcAccelerationStructure = VK_NULL_HANDLE,
        .dstAccelerationStructure = VK_NULL_HANDLE,
        .geometryCount = 2,
        .pGeometries = c.triangles.data(),
        .ppGeometries = nullptr,
        .scratchData{},
    };
    const auto bottom_sizes = logical.GetAccelerationStructureBuildSizes(c.bottom, counts.data());
    Resize(slot.bottom, bottom_sizes.accelerationStructureSize,
           VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR);
    c.bottom.dstAccelerationStructure = *slot.bottom.handle;

    PrepareTop(c.top, slot_index, {}, slot_index);

    const VkDeviceAddress scratch_address =
        Scratch((std::max)(bottom_sizes.buildScratchSize, c.top.scratch));
    c.bottom.scratchData.deviceAddress = scratch_address;
    c.top.info.scratchData.deviceAddress = scratch_address;
    const bool timed = timing == Timing::Collecting;
    const u32 last_queries = num_queries;

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([commands, pool = timed ? *queries : VkQueryPool{}, last_queries](vk::CommandBuffer cmdbuf) {
        const auto& c = *commands;
        constexpr auto build_stage = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        constexpr auto compute_stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        if (pool) {
            cmdbuf.WriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, last_queries);
        }
        // The slot was used for an earlier picture, whose effects have to be done with it.
        Barrier(cmdbuf, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | compute_stage | build_stage,
                VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | BUILD_ACCESS,
                compute_stage | build_stage | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                    VK_ACCESS_TRANSFER_WRITE_BIT | BUILD_ACCESS);
        c.top.Update(cmdbuf);
        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, c.pipeline);
        for (const auto& constants : c.constants) {
            if (constants.num_triangles == 0) {
                continue;
            }
            const u32 groups = Common::DivCeil(constants.num_triangles, 64u);
            cmdbuf.PushConstants(c.layout, VK_SHADER_STAGE_COMPUTE_BIT, constants);
            cmdbuf.Dispatch((std::min)(groups, 1024u), Common::DivCeil(groups, 1024u), 1);
        }
        Barrier(cmdbuf, compute_stage | VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, build_stage,
                VK_ACCESS_SHADER_READ_BIT);
        cmdbuf.BuildAccelerationStructure(c.bottom, c.ranges.data());
        Barrier(cmdbuf, build_stage, BUILD_ACCESS, build_stage, BUILD_ACCESS);
        c.top.Build(cmdbuf);
        if (pool) {
            cmdbuf.WriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, last_queries + 1);
        }
    });
    if (timed) {
        timing = Timing::Waiting;
        timing_tick = scheduler.CurrentTick();
        num_timed = num_queries / 2;
        untimed_scale = num_timed ? static_cast<double>(num_draws) / num_timed : 1.0;
    }
    // The push constants of the game's own shaders are gone.
    scheduler.InvalidateState();

    // Whatever shared the triangles that were here before is gone.
    for (auto& other : slots) {
        if (other.source == slot_index) {
            other.stamp = 0;
        }
    }
    slot.source = slot_index;
    slot.eye = CameraEye(camera.world_to_clip, *rows);
    slot.stamp = last_build = stamp;
    last_build_slot = slot_index;
    slot.triangles = {
        .structure = logical.GetAddress(*slot.top.handle),
        .positions = positions,
        .num_opaque = num_opaque,
        .first_masked = num_opaque,
        .num_masked = num_masked,
        .milliseconds = milliseconds,
    };
}

void SceneGeometry::Share(const SceneCamera& camera, u64 stamp) {
    const auto rows = MakeCameraRows(camera.world_to_clip);
    if (!rows || last_build == 0 || slots[last_build_slot].stamp != last_build) {
        return;
    }
    const auto& source = slots[last_build_slot];
    const size_t slot_index = std::exchange(next_slot, (next_slot + 1) % slots.size());
    if (slot_index == last_build_slot) {
        return;
    }
    auto& slot = slots[slot_index];
    slot.eye = CameraEye(camera.world_to_clip, *rows);
    auto commands = std::make_shared<TopCommands>();
    PrepareTop(*commands, last_build_slot,
               {source.eye[0] - slot.eye[0], source.eye[1] - slot.eye[1],
                source.eye[2] - slot.eye[2]},
               slot_index);
    commands->info.scratchData.deviceAddress = Scratch(commands->scratch);
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([commands](vk::CommandBuffer cmdbuf) {
        constexpr auto build_stage = VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        Barrier(cmdbuf, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | build_stage, BUILD_ACCESS,
                VK_PIPELINE_STAGE_TRANSFER_BIT | build_stage,
                VK_ACCESS_TRANSFER_WRITE_BIT | BUILD_ACCESS);
        commands->Update(cmdbuf);
        Barrier(cmdbuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, build_stage,
                VK_ACCESS_SHADER_READ_BIT);
        commands->Build(cmdbuf);
    });
    slot.source = last_build_slot;
    slot.stamp = stamp;
    slot.triangles = source.triangles;
    slot.triangles.structure = device.GetLogical().GetAddress(*slot.top.handle);
    // Two pictures for the price of one
    slot.triangles.milliseconds = 0.0;
}

} // namespace Vulkan
