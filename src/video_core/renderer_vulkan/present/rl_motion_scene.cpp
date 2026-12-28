// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cmath>
#include <vector>

#include "common/common_types.h"
#include "video_core/host_shaders/vulkan_rl_motion_scene_comp_spv.h"
#include "video_core/renderer_vulkan/present/rl_motion_scene.h"

namespace Vulkan {
namespace {

struct SceneConstants {
    std::array<float, 4> screen;
    std::array<float, 4> depth_source;
    std::array<float, 4> picture_source;
    s32 has_depth;
    s32 reversed;
    s32 has_hud;
};

constexpr u32 NumInputs = 3;

constexpr VkDescriptorType TypeOf(u32 binding) {
    return binding == NumInputs ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

} // Anonymous namespace

RLMotionScene::RLMotionScene(const vk::Device& device_, std::size_t frame_count)
    : device{device_} {
    sampler = device.CreateSampler({
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        // Averaging near and far would make up a surface that is not there.
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .mipLodBias = 0.0f,
        .anisotropyEnable = VK_FALSE,
        .maxAnisotropy = 0.0f,
        .compareEnable = VK_FALSE,
        .compareOp = VK_COMPARE_OP_NEVER,
        .minLod = 0.0f,
        .maxLod = 0.0f,
        .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .unnormalizedCoordinates = VK_FALSE,
    });

    const u32 count = static_cast<u32>(frame_count);
    std::array<VkDescriptorSetLayoutBinding, NumInputs + 1> bindings{};
    const std::array<VkDescriptorPoolSize, 2> pool_sizes{{
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, count * NumInputs},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, count},
    }};
    for (u32 i = 0; i < bindings.size(); ++i) {
        bindings[i] = {
            .binding = i,
            .descriptorType = TypeOf(i),
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr,
        };
    }
    set_layout = device.CreateDescriptorSetLayout({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    });
    descriptor_pool = device.CreateDescriptorPool({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
        .maxSets = count,
        .poolSizeCount = static_cast<u32>(pool_sizes.size()),
        .pPoolSizes = pool_sizes.data(),
    });
    const std::vector<VkDescriptorSetLayout> layouts(frame_count, *set_layout);
    sets = descriptor_pool.Allocate({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .pNext = nullptr,
        .descriptorPool = *descriptor_pool,
        .descriptorSetCount = count,
        .pSetLayouts = layouts.data(),
    });

    static constexpr VkPushConstantRange push_constants{
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        .offset = 0,
        .size = sizeof(SceneConstants),
    };
    pipeline_layout = device.CreatePipelineLayout({
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .setLayoutCount = 1,
        .pSetLayouts = set_layout.address(),
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push_constants,
    });
    const vk::ShaderModule shader = device.CreateShaderModule({
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .codeSize = sizeof(VULKAN_RL_MOTION_SCENE_COMP_SPV),
        .pCode = VULKAN_RL_MOTION_SCENE_COMP_SPV,
    });
    pipeline = device.CreateComputePipeline({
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
}

void RLMotionScene::Update(std::size_t index, const MotionScene& scene, VkImageView result) {
    // The shader ignores what is missing, but every slot needs a valid image.
    const VkImageView depth = scene.depth ? scene.depth : scene.picture_without_hud;
    const bool has_hud = scene.picture && scene.picture_without_hud;
    const VkImageView picture = has_hud ? scene.picture : depth;
    const VkImageView without_hud = has_hud ? scene.picture_without_hud : depth;
    const std::array images{
        VkDescriptorImageInfo{*sampler, depth, VK_IMAGE_LAYOUT_GENERAL},
        VkDescriptorImageInfo{*sampler, picture, VK_IMAGE_LAYOUT_GENERAL},
        VkDescriptorImageInfo{*sampler, without_hud, VK_IMAGE_LAYOUT_GENERAL},
        VkDescriptorImageInfo{VK_NULL_HANDLE, result, VK_IMAGE_LAYOUT_GENERAL},
    };
    std::array<VkWriteDescriptorSet, images.size()> writes;
    for (u32 i = 0; i < writes.size(); ++i) {
        writes[i] = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .pNext = nullptr,
            .dstSet = sets[index],
            .dstBinding = i,
            .dstArrayElement = 0,
            .descriptorCount = 1,
            .descriptorType = TypeOf(i),
            .pImageInfo = &images[i],
            .pBufferInfo = nullptr,
            .pTexelBufferView = nullptr,
        };
    }
    device.UpdateDescriptorSets(writes, {});
}

void RLMotionScene::Draw(vk::CommandBuffer cmdbuf, std::size_t index, const MotionScene& scene,
                         VkImage result, VkExtent2D result_extent) const {
    const bool has_depth = scene.depth != VK_NULL_HANDLE;
    const float width =
        has_depth ? static_cast<float>(scene.used_extent.width) / scene.extent.width : 1.0f;
    const float height =
        has_depth ? static_cast<float>(scene.used_extent.height) / scene.extent.height : 1.0f;
    const SceneConstants constants{
        .screen = scene.screen,
        .depth_source = {scene.crop[0] * width, scene.crop[1] * height, scene.crop[2] * width,
                         scene.crop[3] * height},
        .picture_source = scene.picture_crop,
        .has_depth = has_depth ? 1 : 0,
        .reversed = scene.reversed ? 1 : 0,
        .has_hud = scene.picture && scene.picture_without_hud ? 1 : 0,
    };
    const VkImageMemoryBarrier discard{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = result,
        .subresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    const VkMemoryBarrier before{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
    };
    const VkMemoryBarrier after{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
    };
    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, before, {}, discard);
    cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);
    cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline_layout, 0, sets[index],
                              {});
    cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, constants);
    cmdbuf.Dispatch((result_extent.width + 7) / 8, (result_extent.height + 7) / 8, 1);
    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, after);
}

std::optional<RLMotion::Matrix> RLMotionScene::FrameCamera(const MotionScene& scene) {
    const double crop_width = static_cast<double>(scene.crop[2]) - scene.crop[0];
    const double crop_height = static_cast<double>(scene.crop[3]) - scene.crop[1];
    if (!scene.camera || std::abs(crop_width) < 1e-6 || std::abs(crop_height) < 1e-6) {
        return std::nullopt;
    }
    const double scale_x = scene.screen[2] / crop_width;
    const double scale_y = scene.screen[3] / crop_height;
    const double offset_x = scene.screen[0] - scene.crop[0] * scale_x;
    const double offset_y = scene.screen[1] - scene.crop[1] * scale_y;
    RLMotion::Matrix result = *scene.camera;
    for (std::size_t i = 0; i < 4; ++i) {
        const double w = result[12 + i];
        result[i] = result[i] * scale_x + w * offset_x;
        result[4 + i] = result[4 + i] * scale_y + w * offset_y;
        if (!scene.reversed) {
            result[8 + i] = w - result[8 + i];
        }
    }
    return result;
}

} // namespace Vulkan
