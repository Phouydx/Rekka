// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <span>

#include "common/common_types.h"
#include "video_core/host_shaders/vulkan_rl_motion_camera_comp_spv.h"
#include "video_core/host_shaders/vulkan_rl_motion_fill_comp_spv.h"
#include "video_core/host_shaders/vulkan_rl_motion_filter_comp_spv.h"
#include "video_core/host_shaders/vulkan_rl_motion_interpolate_comp_spv.h"
#include "video_core/host_shaders/vulkan_rl_motion_overlay_comp_spv.h"
#include "video_core/host_shaders/vulkan_rl_motion_pyramid_comp_spv.h"
#include "video_core/host_shaders/vulkan_rl_motion_search_comp_spv.h"
#include "video_core/host_shaders/vulkan_rl_motion_stats_comp_spv.h"
#include "video_core/renderer_vulkan/present/rl_motion.h"

namespace Vulkan {
namespace {

constexpr u32 NumInputs = 8;
constexpr u32 OutputBinding = NumInputs;
constexpr u32 PushConstantSize = 80;
constexpr u32 LocalSize = 8;
/// Motion is searched per block of this many pixels.
constexpr u32 CellSize = 4;
/// The smallest pyramid level keeps at least this many pixels per side.
constexpr u32 MinLevelSize = 16;
/// Frames taller than this are searched at a quarter of their size instead of half.
constexpr u32 LargeHeight = 1620;

struct InterpolateConstants {
    float phase;
    s32 use_depth;
    float still_penalty;
    float motion_scale;
};

struct SearchConstants {
    s32 radius;
    s32 has_coarse;
    s32 subpixel;
    float smoothness;
    s32 camera_scale;
};

struct FillConstants {
    s32 use_depth;
    s32 use_camera;
};

struct CameraConstants {
    std::array<float, 16> to_other; // By columns
    std::array<float, 2> pixels;
};
static_assert(sizeof(CameraConstants) <= PushConstantSize);
static_assert(sizeof(SearchConstants) <= PushConstantSize);

VkExtent2D DivideUp(VkExtent2D size, u32 divisor) {
    return {(size.width + divisor - 1) / divisor, (size.height + divisor - 1) / divisor};
}

constexpr VkImageSubresourceRange ColorRange{
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .baseMipLevel = 0,
    .levelCount = 1,
    .baseArrayLayer = 0,
    .layerCount = 1,
};

void Barrier(vk::CommandBuffer cmdbuf, VkPipelineStageFlags src_stage, VkAccessFlags src_access,
             VkPipelineStageFlags dst_stage, VkAccessFlags dst_access) {
    const VkMemoryBarrier barrier{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
    };
    cmdbuf.PipelineBarrier(src_stage, dst_stage, 0, barrier);
}

void ComputeBarrier(vk::CommandBuffer cmdbuf) {
    Barrier(cmdbuf, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
}

std::optional<RLMotion::Matrix> Invert(const RLMotion::Matrix& matrix) {
    auto from = matrix;
    RLMotion::Matrix result{};
    for (size_t i = 0; i < 4; ++i) {
        result[i * 5] = 1.0;
    }
    for (size_t column = 0; column < 4; ++column) {
        size_t pivot = column;
        for (size_t row = column + 1; row < 4; ++row) {
            if (std::abs(from[row * 4 + column]) > std::abs(from[pivot * 4 + column])) {
                pivot = row;
            }
        }
        const double value = from[pivot * 4 + column];
        if (!std::isfinite(value) || std::abs(value) < 1e-12) {
            return std::nullopt;
        }
        for (size_t i = 0; i < 4; ++i) {
            std::swap(from[pivot * 4 + i], from[column * 4 + i]);
            std::swap(result[pivot * 4 + i], result[column * 4 + i]);
            from[column * 4 + i] /= value;
            result[column * 4 + i] /= value;
        }
        for (size_t row = 0; row < 4; ++row) {
            const double factor = from[row * 4 + column];
            if (row == column || factor == 0.0) {
                continue;
            }
            for (size_t i = 0; i < 4; ++i) {
                from[row * 4 + i] -= factor * from[column * 4 + i];
                result[row * 4 + i] -= factor * result[column * 4 + i];
            }
        }
    }
    return result;
}

/// Moves a point in one frame to where the other camera sees it.
std::optional<std::array<float, 16>> CameraMotion(const RLMotion::Matrix& from,
                                                  const RLMotion::Matrix& to) {
    const auto inverse = Invert(from);
    if (!inverse) {
        return std::nullopt;
    }
    std::array<float, 16> result{};
    for (size_t row = 0; row < 4; ++row) {
        for (size_t column = 0; column < 4; ++column) {
            double sum = 0.0;
            for (size_t i = 0; i < 4; ++i) {
                sum += to[row * 4 + i] * (*inverse)[i * 4 + column];
            }
            if (!std::isfinite(sum)) {
                return std::nullopt;
            }
            result[column * 4 + row] = static_cast<float>(sum);
        }
    }
    return result;
}

} // Anonymous namespace

RLMotion::RLMotion(const vk::Device& device_, const ImageFactory& create_image_,
                   VkExtent2D extent_)
    : device{device_}, create_image{create_image_}, extent{extent_},
      // Motion as fine as at 1080p is enough on a larger screen, and costs a quarter at 4K.
      motion_scale{(std::min)(extent_.width, extent_.height) > LargeHeight ? 4U : 2U} {
    for (auto& texture : history) {
        texture = CreateTexture(extent, VK_FORMAT_R8G8B8A8_UNORM);
    }
    for (auto& texture : scenes) {
        texture = CreateTexture(DivideUp(extent, 2), SceneFormat);
    }
    output = CreateTexture(extent, OutputFormat);
    overlay = CreateTexture(extent, VK_FORMAT_R8G8B8A8_UNORM);
    stats = CreateTexture({1, 1}, VK_FORMAT_R16G16B16A16_SFLOAT);

    VkExtent2D size = DivideUp(extent, motion_scale);
    while (level_count < MaxLevels) {
        const VkExtent2D cells = DivideUp(size, CellSize);
        for (size_t i = 0; i < 2; ++i) {
            luma[i][level_count] = CreateTexture(size, VK_FORMAT_R8_UNORM);
            raw_motion[i][level_count] = CreateTexture(cells, VK_FORMAT_R16G16B16A16_SFLOAT);
            motion[i][level_count] = CreateTexture(cells, VK_FORMAT_R16G16B16A16_SFLOAT);
        }
        ++level_count;
        size = DivideUp(size, 2);
        if ((std::min)(size.width, size.height) < MinLevelSize) {
            break;
        }
    }

    for (auto& texture : camera_motion) {
        texture = CreateTexture(motion[0][0].extent, VK_FORMAT_R16G16B16A16_SFLOAT);
    }
    for (auto& texture : filled_motion) {
        texture = CreateTexture(motion[0][0].extent, VK_FORMAT_R16G16B16A16_SFLOAT);
    }

    CreatePipelines();
    CreateDescriptorSets();
}

RLMotion::~RLMotion() = default;

RLMotion::Texture RLMotion::CreateTexture(VkExtent2D size, VkFormat format) {
    Texture texture;
    texture.extent = size;
    texture.image = create_image({
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {.width = size.width, .height = size.height, .depth = 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT |
                 VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    });
    texture.view = device.CreateImageView({
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .image = *texture.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .components{},
        .subresourceRange = ColorRange,
    });
    return texture;
}

void RLMotion::CreatePipelines() {
    sampler = device.CreateSampler({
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
        .maxAnisotropy = 0.0f,
        .compareEnable = VK_FALSE,
        .compareOp = VK_COMPARE_OP_NEVER,
        .minLod = 0.0f,
        .maxLod = 0.0f,
        .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        .unnormalizedCoordinates = VK_FALSE,
    });

    std::array<VkDescriptorSetLayoutBinding, NumInputs + 1> bindings{};
    for (u32 i = 0; i < bindings.size(); ++i) {
        bindings[i] = {
            .binding = i,
            .descriptorType = i == OutputBinding ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                 : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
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

    static constexpr VkPushConstantRange push_constants{
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        .offset = 0,
        .size = PushConstantSize,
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

    const auto create = [this](std::span<const u32> code) {
        const vk::ShaderModule shader = device.CreateShaderModule({
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .codeSize = code.size_bytes(),
            .pCode = code.data(),
        });
        return device.CreateComputePipeline({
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
    };
    pyramid_pipeline = create(VULKAN_RL_MOTION_PYRAMID_COMP_SPV);
    camera_pipeline = create(VULKAN_RL_MOTION_CAMERA_COMP_SPV);
    search_pipeline = create(VULKAN_RL_MOTION_SEARCH_COMP_SPV);
    filter_pipeline = create(VULKAN_RL_MOTION_FILTER_COMP_SPV);
    fill_pipeline = create(VULKAN_RL_MOTION_FILL_COMP_SPV);
    overlay_pipeline = create(VULKAN_RL_MOTION_OVERLAY_COMP_SPV);
    stats_pipeline = create(VULKAN_RL_MOTION_STATS_COMP_SPV);
    interpolate_pipeline = create(VULKAN_RL_MOTION_INTERPOLATE_COMP_SPV);
}

void RLMotion::CreateDescriptorSets() {
    // Per level: 2 pyramid, 4 search and 2 filter sets.
    // Then 2 statistics, 4 camera, 4 fill, 2 overlay and 2 output sets.
    const u32 max_sets = static_cast<u32>(level_count) * 8 + 14;
    const std::array<VkDescriptorPoolSize, 2> pool_sizes{{
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, max_sets * NumInputs},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, max_sets},
    }};
    descriptor_pool = device.CreateDescriptorPool({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
        .maxSets = max_sets,
        .poolSizeCount = static_cast<u32>(pool_sizes.size()),
        .pPoolSizes = pool_sizes.data(),
    });

    for (size_t slot = 0; slot < 2; ++slot) {
        const size_t older = 1 - slot;
        for (size_t level = 0; level < level_count; ++level) {
            const Texture& source = level == 0 ? history[slot] : luma[slot][level - 1];
            pyramid_sets[slot][level] = MakeSet({&source}, luma[slot][level]);

            const Texture& newer_luma = luma[slot][level];
            const Texture& older_luma = luma[older][level];
            const size_t coarse = (std::min)(level + 1, level_count - 1);
            search_sets[slot][0][level] =
                MakeSet({&older_luma, &newer_luma, &motion[0][coarse], &camera_motion[0]},
                        raw_motion[0][level]);
            search_sets[slot][1][level] =
                MakeSet({&newer_luma, &older_luma, &motion[1][coarse], &camera_motion[1]},
                        raw_motion[1][level]);
        }
        interpolate_sets[slot] =
            MakeSet({&history[older], &history[slot], &filled_motion[0], &filled_motion[1], &stats,
                     &overlay, &scenes[older], &scenes[slot]},
                    output);
        fill_sets[slot][0] =
            MakeSet({&motion[0][0], &motion[1][0], &scenes[older], &camera_motion[0]},
                    filled_motion[0]);
        fill_sets[slot][1] =
            MakeSet({&motion[1][0], &motion[0][0], &scenes[slot], &camera_motion[1]},
                    filled_motion[1]);
        camera_sets[slot][0] = MakeSet({&scenes[older]}, camera_motion[0]);
        camera_sets[slot][1] = MakeSet({&scenes[slot]}, camera_motion[1]);
        overlay_sets[slot] = MakeSet(
            {&history[older], &history[slot], &scenes[older], &scenes[slot]}, overlay);
        stats_sets[slot] = MakeSet({&motion[0][0], &motion[1][0], &scenes[slot]}, stats);
    }
    for (size_t direction = 0; direction < 2; ++direction) {
        for (size_t level = 0; level < level_count; ++level) {
            filter_sets[direction][level] =
                MakeSet({&raw_motion[direction][level]}, motion[direction][level]);
        }
    }
}

VkDescriptorSet RLMotion::MakeSet(std::initializer_list<const Texture*> inputs,
                                  const Texture& result) {
    const VkDescriptorSetLayout layout = *set_layout;
    auto& storage = set_storage.emplace_back(descriptor_pool.Allocate({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .pNext = nullptr,
        .descriptorPool = *descriptor_pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &layout,
    }));
    const VkDescriptorSet set = storage[0];

    std::array<VkDescriptorImageInfo, NumInputs + 1> images;
    std::array<VkWriteDescriptorSet, NumInputs + 1> writes;
    for (u32 i = 0; i < images.size(); ++i) {
        const bool is_output = i == OutputBinding;
        // Shaders ignore the inputs they don't declare, but every slot needs a valid image.
        const Texture& texture =
            is_output ? result : *(i < inputs.size() ? inputs.begin()[i] : inputs.begin()[0]);
        images[i] = {
            .sampler = is_output ? VK_NULL_HANDLE : *sampler,
            .imageView = *texture.view,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        };
        writes[i] = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .pNext = nullptr,
            .dstSet = set,
            .dstBinding = i,
            .dstArrayElement = 0,
            .descriptorCount = 1,
            .descriptorType = is_output ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                        : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &images[i],
            .pBufferInfo = nullptr,
            .pTexelBufferView = nullptr,
        };
    }
    device.UpdateDescriptorSets(writes, {});
    return set;
}

void RLMotion::Dispatch(vk::CommandBuffer cmdbuf, const vk::Pipeline& pipeline,
                        VkDescriptorSet set, VkExtent2D size) const {
    const VkExtent2D groups = DivideUp(size, LocalSize);
    cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);
    cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline_layout, 0, set, {});
    cmdbuf.Dispatch(groups.width, groups.height, 1);
}

void RLMotion::Capture(vk::CommandBuffer cmdbuf, VkImage frame, VkExtent2D frame_extent,
                       const Scene& scene) {
    if (!layouts_ready) {
        std::vector<VkImageMemoryBarrier> barriers;
        const auto prepare = [&barriers](const Texture& texture) {
            if (!texture.image) {
                return;
            }
            barriers.push_back({
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .pNext = nullptr,
                .srcAccessMask = 0,
                .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = *texture.image,
                .subresourceRange = ColorRange,
            });
        };
        prepare(stats);
        prepare(overlay);
        prepare(output);
        for (size_t i = 0; i < 2; ++i) {
            prepare(history[i]);
            prepare(scenes[i]);
            prepare(camera_motion[i]);
            prepare(filled_motion[i]);
            for (size_t level = 0; level < level_count; ++level) {
                prepare(luma[i][level]);
                prepare(raw_motion[i][level]);
                prepare(motion[i][level]);
            }
        }
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                               VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, {}, {}, barriers);
        layouts_ready = true;
    }

    newer = 1 - newer;
    ++captured;

    // Earlier submissions may still be reading the frame that is about to be replaced.
    Barrier(cmdbuf, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

    static constexpr VkImageSubresourceLayers layers{
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    const auto copy = [&cmdbuf](VkImage from, VkExtent2D from_size, const Texture& to,
                                VkFilter filter) {
        const VkImageBlit blit{
            .srcSubresource = layers,
            .srcOffsets = {{0, 0, 0},
                           {static_cast<s32>(from_size.width), static_cast<s32>(from_size.height),
                            1}},
            .dstSubresource = layers,
            .dstOffsets = {{0, 0, 0},
                           {static_cast<s32>(to.extent.width), static_cast<s32>(to.extent.height),
                            1}},
        };
        cmdbuf.BlitImage(from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, *to.image,
                         VK_IMAGE_LAYOUT_GENERAL, blit, filter);
    };
    copy(frame, frame_extent, history[newer], VK_FILTER_LINEAR);
    has_depth[newer] = scene.image != VK_NULL_HANDLE && scene.has_depth;
    has_hud[newer] = scene.image != VK_NULL_HANDLE && scene.has_hud;
    cameras[newer] = has_depth[newer] ? scene.camera : std::nullopt;
    if (has_depth[newer] || has_hud[newer]) {
        // Averaging near and far would make up a surface that is not there.
        copy(scene.image, scene.extent, scenes[newer], VK_FILTER_NEAREST);
    }
    Barrier(cmdbuf, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

    for (size_t level = 0; level < level_count; ++level) {
        const s32 from_color = level == 0 ? static_cast<s32>(motion_scale) : 0;
        cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, from_color);
        Dispatch(cmdbuf, pyramid_pipeline, pyramid_sets[newer][level], luma[newer][level].extent);
        ComputeBarrier(cmdbuf);
    }

    if (!Ready()) {
        return;
    }

    const size_t older = 1 - newer;
    const bool use_depth = has_depth[0] && has_depth[1];
    use_camera = false;
    if (use_depth && cameras[0] && cameras[1]) {
        const std::array to_other{CameraMotion(*cameras[older], *cameras[newer]),
                                  CameraMotion(*cameras[newer], *cameras[older])};
        use_camera = to_other[0] && to_other[1];
        for (size_t direction = 0; use_camera && direction < 2; ++direction) {
            const VkExtent2D pixels = luma[0][0].extent;
            const CameraConstants constants{
                .to_other = *to_other[direction],
                .pixels = {static_cast<float>(pixels.width), static_cast<float>(pixels.height)},
            };
            cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, constants);
            Dispatch(cmdbuf, camera_pipeline, camera_sets[newer][direction],
                     camera_motion[direction].extent);
        }
        ComputeBarrier(cmdbuf);
    }

    for (size_t level = level_count; level-- > 0;) {
        const bool is_smallest = level + 1 == level_count;
        const SearchConstants constants{
            .radius = is_smallest ? 4 : level == 0 ? 1 : 2,
            .has_coarse = is_smallest ? 0 : 1,
            .subpixel = level == 0 ? 1 : 0,
            .smoothness = 0.0015f,
            .camera_scale = use_camera ? 1 << level : 0,
        };
        cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, constants);
        for (size_t direction = 0; direction < 2; ++direction) {
            Dispatch(cmdbuf, search_pipeline, search_sets[newer][direction][level],
                     raw_motion[direction][level].extent);
        }
        ComputeBarrier(cmdbuf);
        for (size_t direction = 0; direction < 2; ++direction) {
            Dispatch(cmdbuf, filter_pipeline, filter_sets[direction][level],
                     motion[direction][level].extent);
        }
        ComputeBarrier(cmdbuf);
    }
    Dispatch(cmdbuf, stats_pipeline, stats_sets[newer], stats.extent);
    const FillConstants fill_constants{
        .use_depth = use_depth ? 1 : 0,
        .use_camera = use_camera ? 1 : 0,
    };
    cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, fill_constants);
    for (size_t direction = 0; direction < 2; ++direction) {
        Dispatch(cmdbuf, fill_pipeline, fill_sets[newer][direction],
                 filled_motion[direction].extent);
    }
    const s32 use_hud = has_hud[0] && has_hud[1] ? 1 : 0;
    cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, use_hud);
    Dispatch(cmdbuf, overlay_pipeline, overlay_sets[newer], overlay.extent);
    ComputeBarrier(cmdbuf);
}

VkImage RLMotion::Interpolate(vk::CommandBuffer cmdbuf, float phase) {
    // The previous picture may still be on its way to the screen.
    Barrier(cmdbuf, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    const InterpolateConstants constants{
        .phase = phase,
        .use_depth = has_depth[0] && has_depth[1] ? 1 : 0,
        .still_penalty = use_camera ? 0.03f : 0.0f,
        .motion_scale = static_cast<float>(motion_scale),
    };
    cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, constants);
    Dispatch(cmdbuf, interpolate_pipeline, interpolate_sets[newer], extent);
    Barrier(cmdbuf, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    return *output.image;
}

} // namespace Vulkan
