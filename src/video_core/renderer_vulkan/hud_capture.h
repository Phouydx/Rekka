// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <vector>

#include "common/common_types.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class Device;
class MemoryAllocator;
class Scheduler;

/// Keeps a copy of the picture from just before a game draws its interface over it.
///
/// Hearts, maps and text are nearly always drawn last, straight to the display image, blended and
/// without a depth test. So the copy is made before the first such draw that is not the first draw
/// of the picture. Whatever differs between the copy and the shown picture is the interface.
class HudCapture {
public:
    struct Draw {
        VkImage color{}; ///< First color target, if any
        VkExtent2D extent{};
        bool blended{};
        bool tests_depth{};
    };

    explicit HudCapture(const Device& device, MemoryAllocator& allocator, Scheduler& scheduler);
    ~HudCapture();

    /// Somebody uses the copy. Without calls to this, nothing is tracked or copied.
    void Request() {
        requested_presents = 8;
    }
    bool IsActive() const {
        return requested_presents != 0;
    }

    /// Call before a draw is recorded. Returns true when a copy was recorded, which ends the
    /// render pass.
    bool BeforeDraw(const Draw& draw);
    /// Call when a picture is about to be shown, with the format it is shown in. Returns the
    /// picture without the interface, or null when there is none.
    VkImageView OnPresent(VkImage color, VkExtent2D extent, VkFormat format);

private:
    struct Copy {
        VkImage owner{}; ///< Display image that this belongs to
        vk::Image image;
        vk::ImageView view;
        VkExtent2D extent{};
        VkFormat format{};
        u32 num_copies{}; ///< Of this picture
        bool begun{};     ///< The picture has a draw
        bool valid{};
        bool shown{}; ///< The next draw starts a new picture
        u64 last_draw{};
    };
    struct Retired {
        vk::Image image;
        vk::ImageView view;
        u64 tick{};
    };

    Copy& FindCopy(VkImage color);
    void Record(Copy& copy);
    void Retire(Copy& copy);

    const Device& device;
    MemoryAllocator& allocator;
    Scheduler& scheduler;

    std::array<VkImage, 8> display_images{};
    size_t next_display_image{};
    VkExtent2D display_extent{};
    VkFormat display_format{};
    std::array<Copy, 4> copies;
    std::vector<Retired> retired;
    VkImage current{}; ///< Display image that was drawn to last
    u64 present_count{};
    u32 requested_presents{};
};

} // namespace Vulkan
