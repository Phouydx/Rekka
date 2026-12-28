// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>

#include "common/common_types.h"
#include "common/div_ceil.h"
#include "video_core/host_shaders/vulkan_ray_lighting_comp_spv.h"
#include "video_core/renderer_vulkan/present/ray_tracing.h"
#include "video_core/renderer_vulkan/present/util.h"
#include "video_core/renderer_vulkan/scene_capture.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/vulkan_common/vulkan_device.h"

namespace Vulkan {

std::optional<RayConstants> MakeRayConstants(const SceneDepth& depth, const RaySettings& settings) {
    if (!depth.camera || !depth.triangles) {
        return std::nullopt;
    }
    Matrix matrix = depth.camera->world_to_screen;
    for (size_t i = 0; i < 4; ++i) {
        matrix[i] *= depth.shown[0];
        matrix[4 + i] *= depth.shown[1];
    }
    const auto rows = MakeCameraRows(matrix);
    if (!rows) {
        return std::nullopt;
    }
    // The depth buffer holds a + b / distance.
    double length = 0.0;
    double a = 0.0;
    for (size_t i = 0; i < 3; ++i) {
        length += matrix[12 + i] * matrix[12 + i];
        a += matrix[8 + i] * matrix[12 + i];
    }
    a /= length;
    const double b = matrix[11] - a * matrix[15];

    RayConstants result;
    for (size_t row = 0; row < 3; ++row) {
        for (size_t column = 0; column < 3; ++column) {
            result.world_to_screen[row][column] =
                static_cast<float>(rows->forward[row * 3 + column]);
            result.screen_to_world[row][column] =
                static_cast<float>(rows->inverse[row * 3 + column]);
        }
    }
    // Effects always get depth with 1 at the camera.
    result.world_to_screen[0][3] = static_cast<float>(depth.reversed ? b : -b);
    result.world_to_screen[1][3] = static_cast<float>(depth.reversed ? a : 1.0 - a);
    result.world_to_screen[2][3] = (std::max)(settings.size, 0.001f);
    result.screen_to_world[0][3] = settings.mirror;
    result.structure = depth.triangles->structure;
    result.positions = depth.triangles->positions;
    result.first_masked = depth.triangles->first_masked;
    result.frame = settings.frame;
    result.num_rays = std::clamp(settings.rays, 1u, 16u);
    return result;
}

RayTracer::RayTracer(const Device& device, const Images& images)
    : extent{images.extent}, picture{images.picture} {
    const auto& logical = device.GetLogical();
    sampler = logical.CreateSampler({
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .mipLodBias = 0.0f,
        .anisotropyEnable = VK_FALSE,
        .maxAnisotropy = 1.0f,
        .compareEnable = VK_FALSE,
        .compareOp = VK_COMPARE_OP_NEVER,
        .minLod = 0.0f,
        .maxLod = VK_LOD_CLAMP_NONE,
        .borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
        .unnormalizedCoordinates = VK_FALSE,
    });
    constexpr auto SAMPLED = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    constexpr auto STORAGE = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const std::array views{images.color, images.depth, images.light, images.normal, images.mirror};
    const std::array types{SAMPLED, SAMPLED, STORAGE, STORAGE, STORAGE};
    std::array<VkDescriptorSetLayoutBinding, 5> bindings;
    for (u32 i = 0; i < bindings.size(); ++i) {
        bindings[i] = {i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }
    set_layout = logical.CreateDescriptorSetLayout({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    });
    constexpr std::array pool_sizes{VkDescriptorPoolSize{SAMPLED, 2},
                                    VkDescriptorPoolSize{STORAGE, 3}};
    pool = logical.CreateDescriptorPool({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
        .maxSets = 1,
        .poolSizeCount = static_cast<u32>(pool_sizes.size()),
        .pPoolSizes = pool_sizes.data(),
    });
    sets =
        CreateWrappedDescriptorSets(pool, vk::Span<VkDescriptorSetLayout>(set_layout.address(), 1));
    std::array<VkDescriptorImageInfo, 5> infos;
    std::array<VkWriteDescriptorSet, 5> writes;
    for (u32 i = 0; i < writes.size(); ++i) {
        infos[i] = {types[i] == SAMPLED ? *sampler : VkSampler{}, views[i],
                    VK_IMAGE_LAYOUT_GENERAL};
        writes[i] = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .pNext = nullptr,
            .dstSet = sets[0],
            .dstBinding = i,
            .dstArrayElement = 0,
            .descriptorCount = 1,
            .descriptorType = types[i],
            .pImageInfo = &infos[i],
            .pBufferInfo = nullptr,
            .pTexelBufferView = nullptr,
        };
    }
    logical.UpdateDescriptorSets(writes, {});

    const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(RayConstants)};
    layout = logical.CreatePipelineLayout({
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .setLayoutCount = 1,
        .pSetLayouts = set_layout.address(),
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &range,
    });
    const vk::ShaderModule shader = BuildShader(device, VULKAN_RAY_LIGHTING_COMP_SPV);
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
        .layout = *layout,
        .basePipelineHandle = nullptr,
        .basePipelineIndex = 0,
    });
}

RayTracer::~RayTracer() = default;

void RayTracer::Record(vk::CommandBuffer cmdbuf, RayConstants constants) const {
    // An image is a fraction of the picture, rounded up.
    const auto step = [](u32 whole, u32 part) {
        return (std::max)(std::round(static_cast<float>(whole) / static_cast<float>(part)), 1.0f);
    };
    const float x = step(picture.width, extent.width);
    const float y = step(picture.height, extent.height);
    constants.screen_to_world[1][3] = x / static_cast<float>(picture.width);
    constants.screen_to_world[2][3] = y / static_cast<float>(picture.height);
    constants.center = 0.5f / x;
    cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);
    cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, sets[0], {});
    cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT, constants);
    cmdbuf.Dispatch(Common::DivCeil(extent.width, 8u), Common::DivCeil(extent.height, 8u), 1);
}

} // namespace Vulkan
