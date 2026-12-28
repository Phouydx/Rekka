// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <functional>
#include <optional>
#include <vector>

#include "common/common_types.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

/// RL-Motion: draws extra frames between two finished ones, from the pictures alone. Knowing the
/// depth, the camera and the interface of the game makes them better.
/// Records into command buffers of the caller, which must submit them in order to one queue.
class RLMotion {
public:
    using ImageFactory = std::function<vk::Image(const VkImageCreateInfo&)>;

    /// Format of the image returned by Interpolate.
    static constexpr VkFormat OutputFormat = VK_FORMAT_R8G8B8A8_UNORM;
    /// Format of the scene image given to Capture.
    static constexpr VkFormat SceneFormat = VK_FORMAT_R32G32_SFLOAT;

    /// Four rows of four numbers, used with column vectors.
    using Matrix = std::array<double, 16>;

    /// What is known about a frame besides its colors.
    struct Scene {
        /// A color image in the TRANSFER_SRC_OPTIMAL layout. Red is the depth, where greater is
        /// nearer, and green is 1 where the game drew its interface.
        VkImage image{};
        VkExtent2D extent{};
        bool has_depth{}; ///< Makes the edges of moving objects cleaner
        bool has_hud{};   ///< Keeps the interface in its place
        /// From the world of the game to the frame, where x and y go from 0 to 1 and z is the
        /// depth in the image, after dividing by w. Helps when the camera moves fast.
        std::optional<Matrix> camera{};
    };

    explicit RLMotion(const vk::Device& device, const ImageFactory& create_image,
                      VkExtent2D extent);
    ~RLMotion();

    /// Takes a finished frame, which must be in the TRANSFER_SRC_OPTIMAL layout, and finds the
    /// motion since the previous one.
    void Capture(vk::CommandBuffer cmdbuf, VkImage frame, VkExtent2D frame_extent,
                 const Scene& scene);

    /// Draws the frame at the given phase between the last two captured frames, where 0 is the
    /// older one and 1 the newer one. Returns an image in the GENERAL layout, ready for transfer
    /// reads. It is only valid until the next call.
    VkImage Interpolate(vk::CommandBuffer cmdbuf, float phase);

    /// Forgets the captured frames, so nothing is drawn across a gap.
    void Reset() {
        captured = 0;
    }

    /// Returns true when there are two frames to draw between.
    [[nodiscard]] bool Ready() const {
        return captured >= 2;
    }

    [[nodiscard]] VkExtent2D Extent() const {
        return extent;
    }

private:
    struct Texture {
        vk::Image image;
        vk::ImageView view;
        VkExtent2D extent{};
    };

    static constexpr size_t MaxLevels = 7;

    Texture CreateTexture(VkExtent2D size, VkFormat format);
    void CreatePipelines();
    void CreateDescriptorSets();
    VkDescriptorSet MakeSet(std::initializer_list<const Texture*> inputs, const Texture& output);
    void Dispatch(vk::CommandBuffer cmdbuf, const vk::Pipeline& pipeline, VkDescriptorSet set,
                  VkExtent2D size) const;

    const vk::Device& device;
    const ImageFactory create_image;
    const VkExtent2D extent;
    const u32 motion_scale; ///< Size of a pixel that is searched, in pixels of the frame
    size_t level_count{};

    std::array<Texture, 2> history;
    std::array<Texture, 2> scenes;
    std::array<bool, 2> has_depth{};
    std::array<bool, 2> has_hud{};
    std::array<std::optional<Matrix>, 2> cameras{};
    std::array<std::array<Texture, MaxLevels>, 2> luma;
    // First index: 0 is older to newer, 1 is newer to older.
    std::array<std::array<Texture, MaxLevels>, 2> raw_motion;
    std::array<std::array<Texture, MaxLevels>, 2> motion;
    std::array<Texture, 2> camera_motion;
    std::array<Texture, 2> filled_motion;
    Texture overlay;
    Texture stats;
    Texture output;

    vk::Sampler sampler;
    vk::DescriptorSetLayout set_layout;
    vk::DescriptorPool descriptor_pool;
    std::vector<vk::DescriptorSets> set_storage;
    vk::PipelineLayout pipeline_layout;
    vk::Pipeline pyramid_pipeline;
    vk::Pipeline camera_pipeline;
    vk::Pipeline search_pipeline;
    vk::Pipeline filter_pipeline;
    vk::Pipeline fill_pipeline;
    vk::Pipeline overlay_pipeline;
    vk::Pipeline stats_pipeline;
    vk::Pipeline interpolate_pipeline;

    // Sets that depend on which history slot holds the newer frame have that slot as first index.
    std::array<std::array<VkDescriptorSet, MaxLevels>, 2> pyramid_sets{};
    std::array<std::array<VkDescriptorSet, 2>, 2> camera_sets{};
    std::array<std::array<std::array<VkDescriptorSet, MaxLevels>, 2>, 2> search_sets{};
    std::array<std::array<VkDescriptorSet, MaxLevels>, 2> filter_sets{};
    std::array<std::array<VkDescriptorSet, 2>, 2> fill_sets{};
    std::array<VkDescriptorSet, 2> overlay_sets{};
    std::array<VkDescriptorSet, 2> interpolate_sets{};
    std::array<VkDescriptorSet, 2> stats_sets{};

    bool layouts_ready{};
    bool use_camera{};
    size_t newer{};
    u64 captured{};
};

} // namespace Vulkan
