// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>

#include "common/logging.h"
#include "video_core/renderer_vulkan/hud_capture.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

namespace Vulkan {

namespace {

/// Games that draw their scene straight to the display image may need more than one.
constexpr u32 MAX_COPIES = 3;
/// After this many presents without a draw, the game fills the display image in another way.
constexpr u64 DRAW_TIMEOUT = 8;

} // Anonymous namespace

HudCapture::HudCapture(const Device& device_, MemoryAllocator& allocator_, Scheduler& scheduler_)
    : device{device_}, allocator{allocator_}, scheduler{scheduler_} {}

HudCapture::~HudCapture() = default;

HudCapture::Copy& HudCapture::FindCopy(VkImage color) {
    const auto it = std::ranges::find(copies, color, &Copy::owner);
    if (it != copies.end()) {
        return *it;
    }
    auto& oldest = *std::ranges::min_element(copies, {}, &Copy::last_draw);
    oldest.owner = color;
    return oldest;
}

bool HudCapture::BeforeDraw(const Draw& draw) {
    // Drawing to a part of the image, or to an image that got the handle of an old one.
    if (draw.color == VK_NULL_HANDLE || draw.extent.width < display_extent.width ||
        draw.extent.height < display_extent.height ||
        std::ranges::find(display_images, draw.color) == display_images.end()) {
        return false;
    }
    auto& copy = FindCopy(draw.color);
    copy.last_draw = present_count;
    // Games with a single display image never change to another one.
    if (current != draw.color || copy.shown) {
        current = draw.color;
        copy.shown = false;
        copy.begun = false;
        copy.valid = false;
        copy.num_copies = 0;
    }
    if (!copy.begun) {
        // Some games blend their scene onto an empty picture.
        copy.begun = true;
        return false;
    }
    if (draw.tests_depth) {
        // More of the scene
        copy.valid = copy.valid && draw.blended;
        return false;
    }
    if (!draw.blended || copy.valid || copy.num_copies == MAX_COPIES) {
        return false;
    }
    Record(copy);
    return true;
}

VkImageView HudCapture::OnPresent(VkImage color, VkExtent2D extent, VkFormat format) {
    ++present_count;
    std::erase_if(retired, [this](const Retired& old) { return scheduler.IsFree(old.tick); });
    if (requested_presents == 0) {
        for (auto& copy : copies) {
            Retire(copy);
        }
        current = VK_NULL_HANDLE;
        return VK_NULL_HANDLE;
    }
    --requested_presents;
    if (color == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    display_extent = extent;
    display_format = format;
    if (std::ranges::find(display_images, color) == display_images.end()) {
        display_images[next_display_image] = color;
        next_display_image = (next_display_image + 1) % display_images.size();
    }
    const auto it = std::ranges::find(copies, color, &Copy::owner);
    if (it != copies.end()) {
        it->shown = true;
    }
    if (it == copies.end() || !it->valid || it->format != format ||
        it->extent.width != extent.width || it->extent.height != extent.height ||
        it->last_draw + DRAW_TIMEOUT < present_count) {
        return VK_NULL_HANDLE;
    }
    return *it->view;
}

void HudCapture::Retire(Copy& copy) {
    if (copy.image) {
        retired.push_back({std::move(copy.image), std::move(copy.view), scheduler.CurrentTick()});
    }
    copy = {};
}

void HudCapture::Record(Copy& copy) {
    const bool create = !copy.image || copy.format != display_format ||
                        copy.extent.width != display_extent.width ||
                        copy.extent.height != display_extent.height;
    if (create) {
        if (copy.image) {
            retired.push_back(
                {std::move(copy.image), std::move(copy.view), scheduler.CurrentTick()});
        }
        copy.format = display_format;
        copy.extent = display_extent;
        copy.image = allocator.CreateImage({
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = copy.format,
            .extent = {copy.extent.width, copy.extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        });
        copy.view = device.GetLogical().CreateImageView({
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .image = *copy.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = copy.format,
            .components{},
            .subresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        });
        LOG_INFO(Render_Vulkan, "Found the interface of the game, {}x{}", copy.extent.width,
                 copy.extent.height);
    }
    ++copy.num_copies;
    copy.valid = true;

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([source = copy.owner, target = *copy.image, extent = copy.extent,
                      create](vk::CommandBuffer cmdbuf) {
        static constexpr VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        static constexpr VkImageSubresourceLayers layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        static constexpr VkMemoryBarrier before{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        };
        static constexpr VkMemoryBarrier after{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        };
        if (create) {
            const VkImageMemoryBarrier layout{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .pNext = nullptr,
                .srcAccessMask = 0,
                .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = target,
                .subresourceRange = range,
            };
            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT, 0, layout);
        }
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0, before);
        const VkImageCopy region{
            .srcSubresource = layers,
            .srcOffset = {},
            .dstSubresource = layers,
            .dstOffset = {},
            .extent = {extent.width, extent.height, 1},
        };
        cmdbuf.CopyImage(source, VK_IMAGE_LAYOUT_GENERAL, target, VK_IMAGE_LAYOUT_GENERAL, region);
        // The copy did not change the image of the game, but the next draw must wait for it.
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                               0, after);
    });
}

} // namespace Vulkan
