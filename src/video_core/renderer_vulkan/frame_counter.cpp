// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <string>

#include <fmt/format.h>

#include "common/settings.h"
#include "video_core/renderer_vulkan/frame_counter.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

namespace Vulkan {
namespace {

constexpr u32 GlyphWidth = 5;
constexpr u32 GlyphHeight = 7;
constexpr u32 Border = 2;

/// Rows from top to bottom, with the leftmost pixel in the highest of five bits. '/' comes before
/// '0' in ASCII, so it is the first one.
constexpr std::array<std::array<u8, GlyphHeight>, 11> Glyphs{{
    {0b00001, 0b00001, 0b00010, 0b00100, 0b01000, 0b10000, 0b10000}, // /
    {0b01110, 0b10001, 0b10001, 0b10001, 0b10001, 0b10001, 0b01110}, // 0
    {0b00100, 0b01100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110}, // 1
    {0b01110, 0b10001, 0b00001, 0b00010, 0b00100, 0b01000, 0b11111}, // 2
    {0b11111, 0b00010, 0b00100, 0b00010, 0b00001, 0b10001, 0b01110}, // 3
    {0b00010, 0b00110, 0b01010, 0b10010, 0b11111, 0b00010, 0b00010}, // 4
    {0b11111, 0b10000, 0b11110, 0b00001, 0b00001, 0b10001, 0b01110}, // 5
    {0b00110, 0b01000, 0b10000, 0b11110, 0b10001, 0b10001, 0b01110}, // 6
    {0b11111, 0b00001, 0b00010, 0b00100, 0b01000, 0b01000, 0b01000}, // 7
    {0b01110, 0b10001, 0b10001, 0b01110, 0b10001, 0b10001, 0b01110}, // 8
    {0b01110, 0b10001, 0b10001, 0b01111, 0b00001, 0b00010, 0b01100}, // 9
}};

/// Bytes between two slots. Offsets of copies have to be a multiple of 4.
constexpr VkDeviceSize SlotSize(u32 scale) {
    return VkDeviceSize{CounterPicture::MaxWidth} * CounterPicture::MaxHeight * scale * scale *
           sizeof(u32);
}

} // Anonymous namespace

CounterPicture CounterPicture::Make(PictureRates::Rates rates, u32 scale) {
    const std::string text =
        fmt::format("{}/{}", (std::min)(rates.real, 9999U), (std::min)(rates.shown, 9999U));
    CounterPicture picture;
    picture.width = (static_cast<u32>(text.size()) * (GlyphWidth + 1) - 1 + 2 * Border) * scale;
    picture.height = (GlyphHeight + 2 * Border) * scale;
    picture.pixels.assign(size_t{picture.width} * picture.height, BoxColor);
    for (u32 y = 0; y < GlyphHeight * scale; ++y) {
        u32* const row = &picture.pixels[size_t{y + Border * scale} * picture.width];
        for (u32 x = 0; x < picture.width - 2 * Border * scale; ++x) {
            const u32 column = x / scale;
            const u32 glyph_column = column % (GlyphWidth + 1);
            const auto& glyph = Glyphs[static_cast<size_t>(text[column / (GlyphWidth + 1)] - '/')];
            if (glyph_column < GlyphWidth &&
                (glyph[y / scale] >> (GlyphWidth - 1 - glyph_column) & 1) != 0) {
                row[x + Border * scale] = TextColor;
            }
        }
    }
    return picture;
}

u32 CounterPicture::Scale(u32 window_height) {
    return std::clamp(window_height / 360, 1U, 12U);
}

bool FrameCounter::IsEnabled() {
    return Settings::values.frame_counter.GetValue() != Settings::FrameCounterPosition::Off;
}

bool FrameCounter::Supports(VkFormat format) {
    switch (format) {
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
        return true;
    default:
        return false;
    }
}

void FrameCounter::CountFrame() {
    if (IsEnabled()) {
        rates.CountFrame(PictureRates::Clock::now());
    }
}

void FrameCounter::CountPicture() {
    if (IsEnabled()) {
        rates.CountPicture(PictureRates::Clock::now());
    }
}

void FrameCounter::Upload(u32 scale) {
    if (!buffer || buffer_scale != scale) {
        // The size of the window changed. The swapchain was made again for that, which waits until
        // the graphics card is done with the old buffer.
        buffer = memory_allocator.CreateBuffer(
            {
                .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .size = SlotSize(scale) * NumSlots,
                .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .queueFamilyIndexCount = 0,
                .pQueueFamilyIndices = nullptr,
            },
            MemoryUsage::Upload);
        buffer_scale = scale;
    }
    slot = (slot + 1) % NumSlots;
    const CounterPicture picture = CounterPicture::Make(rates.Current(), scale);
    width = picture.width;
    height = picture.height;
    std::memcpy(buffer.Mapped().data() + SlotSize(scale) * slot, picture.pixels.data(),
                picture.pixels.size() * sizeof(u32));
    buffer.Flush();
}

void FrameCounter::Draw(vk::CommandBuffer cmdbuf, VkImage image, VkFormat format,
                        VkExtent2D extent) {
    if (!IsEnabled() || !Supports(format)) {
        return;
    }
    const u32 scale = CounterPicture::Scale(extent.height);
    if (rates.Update(PictureRates::Clock::now()) || !buffer || buffer_scale != scale) {
        Upload(scale);
    }
    const u32 margin = 4 * scale;
    if (width + 2 * margin > extent.width || height + 2 * margin > extent.height) {
        return;
    }
    const auto position = Settings::values.frame_counter.GetValue();
    const bool right = position == Settings::FrameCounterPosition::TopRight ||
                       position == Settings::FrameCounterPosition::BottomRight;
    const bool bottom = position == Settings::FrameCounterPosition::BottomLeft ||
                        position == Settings::FrameCounterPosition::BottomRight;
    static constexpr VkMemoryBarrier after_picture{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
    };
    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                           after_picture);
    const VkBufferImageCopy copy{
        .bufferOffset = SlotSize(scale) * slot,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        .imageOffset =
            {
                .x = static_cast<s32>(right ? extent.width - width - margin : margin),
                .y = static_cast<s32>(bottom ? extent.height - height - margin : margin),
                .z = 0,
            },
        .imageExtent = {.width = width, .height = height, .depth = 1},
    };
    cmdbuf.CopyBufferToImage(*buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy);
}

} // namespace Vulkan
