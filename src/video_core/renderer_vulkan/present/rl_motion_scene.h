// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <optional>

#include "video_core/renderer_vulkan/present/rl_motion.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

/// The depth, the camera and the interface of a game picture, and where that picture is in the finished frame.
struct MotionScene {
    VkImageView depth{};     ///< Depth aspect only, in the GENERAL layout. Can be null
    VkExtent2D extent{};     ///< Size of the depth buffer
    VkExtent2D used_extent{}; ///< The part the game draws to
    bool reversed{};         ///< 1 is at the camera
    /// The part of the depth that is shown: left, top, right and bottom, where 1 is the end of the
    /// used part.
    std::array<float, 4> crop{0.0f, 0.0f, 1.0f, 1.0f};

    VkImageView picture{};             ///< The game picture, in the GENERAL layout
    VkImageView picture_without_hud{}; ///< The same before the interface was drawn. Can be null
    /// The part of the picture that is shown.
    std::array<float, 4> picture_crop{0.0f, 0.0f, 1.0f, 1.0f};

    /// Where it is in the frame: position and size, from 0 to 1.
    std::array<float, 4> screen{0.0f, 0.0f, 1.0f, 1.0f};
    /// From the world of the game to the used part, where x and y go from 0 to 1, y points down
    /// and z is the value in the depth buffer.
    std::optional<RLMotion::Matrix> camera{};
};

/// Lays what is known about a game picture over finished frames, for RL-Motion.
class RLMotionScene {
public:
    explicit RLMotionScene(const vk::Device& device, std::size_t frame_count);

    /// Points one of the sets at the images of a scene and the one they go to. The GPU may not be
    /// using that set.
    void Update(std::size_t index, const MotionScene& scene, VkImageView result);

    /// Records the drawing. The result is discarded first and ends up in the GENERAL layout.
    void Draw(vk::CommandBuffer cmdbuf, std::size_t index, const MotionScene& scene,
              VkImage result, VkExtent2D result_extent) const;

    /// Returns the camera for the result.
    static std::optional<RLMotion::Matrix> FrameCamera(const MotionScene& scene);

private:
    const vk::Device& device;
    vk::Sampler sampler;
    vk::DescriptorSetLayout set_layout;
    vk::DescriptorPool descriptor_pool;
    vk::DescriptorSets sets;
    vk::PipelineLayout pipeline_layout;
    vk::Pipeline pipeline;
};

} // namespace Vulkan
