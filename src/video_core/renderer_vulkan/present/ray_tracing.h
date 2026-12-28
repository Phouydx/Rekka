// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <optional>

#include "common/common_types.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class Device;
struct SceneDepth;

struct RaySettings {
    u32 rays{1};    ///< For each pixel
    float size{};   ///< How far corners reach
    float mirror{}; ///< Strength of the mirror images
    u32 frame{};    ///< Changes the noise
};

/// The numbers for one picture, as the shader reads them.
struct RayConstants {
    std::array<std::array<float, 4>, 3> world_to_screen{};
    std::array<std::array<float, 4>, 3> screen_to_world{};
    VkDeviceAddress structure{};
    VkDeviceAddress positions{};
    u32 first_masked{};
    u32 frame{};
    u32 num_rays{};
    float center{}; ///< This and two of the numbers above are set while recording
};
static_assert(sizeof(RayConstants) == 128, "Not every device has more push constants");

/// Returns nothing when the picture has no camera or no triangles.
std::optional<RayConstants> MakeRayConstants(const SceneDepth& depth, const RaySettings& settings);

/// Follows light through the triangles of a scene. All images have the same size.
class RayTracer {
public:
    struct Images {
        VkImageView color{};  ///< Linear light, with smaller copies
        VkImageView depth{};  ///< 1 at the camera, 0 far away
        VkImageView light{};  ///< Written, light from other surfaces and how open the place is
        VkImageView normal{}; ///< Written, direction of the surface and its distance
        VkImageView mirror{}; ///< Written, mirror image times its strength, and the strength
        VkExtent2D extent{};
        VkExtent2D picture{}; ///< Size of the whole picture. The images may be a fraction of it.
    };

    explicit RayTracer(const Device& device, const Images& images);
    ~RayTracer();

    void Record(vk::CommandBuffer cmdbuf, RayConstants constants) const;

private:
    VkExtent2D extent;
    VkExtent2D picture;
    vk::Sampler sampler;
    vk::DescriptorSetLayout set_layout;
    vk::DescriptorPool pool;
    vk::DescriptorSets sets;
    vk::PipelineLayout layout;
    vk::Pipeline pipeline;
};

} // namespace Vulkan
