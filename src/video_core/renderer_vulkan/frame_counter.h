// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "common/common_types.h"
#include "video_core/renderer_vulkan/picture_rates.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Settings {
enum class FrameCounterPosition : u32;
}

namespace Vulkan {

class MemoryAllocator;

/// The numbers of the counter as pixels, such as "60/120".
struct CounterPicture {
    // Only shades of gray, which are the same in RGBA and BGRA.
    static constexpr u32 TextColor = 0xFFFFFFFF;
    static constexpr u32 BoxColor = 0xFF101010;

    /// Largest size at a scale of 1, for four digits on both sides.
    static constexpr u32 MaxWidth = 9 * 6 - 1 + 4;
    static constexpr u32 MaxHeight = 7 + 4;

    static CounterPicture Make(PictureRates::Rates rates, u32 scale);

    /// Returns how large to draw in a window of this height.
    static u32 Scale(u32 window_height);

    u32 width{};
    u32 height{};
    std::vector<u32> pixels;
};

/// Draws "real frames / shown pictures" per second in a corner of what the display gets, after
/// frame generation, so that the digits are never part of a generated picture.
/// Not thread safe: use it from the thread that presents.
class FrameCounter {
public:
    explicit FrameCounter(const MemoryAllocator& memory_allocator_)
        : memory_allocator{memory_allocator_} {}

    /// Returns true when the user wants to see the counter.
    static bool IsEnabled();

    /// Returns true when the counter can write pixels of this format.
    static bool Supports(VkFormat format);

    /// Call for every new frame of the game that is shown.
    void CountFrame();

    /// Call after a picture was handed to the display.
    void CountPicture();

    /// Records drawing the counter to an image in the TRANSFER_DST_OPTIMAL layout that was just
    /// written by a transfer. Does nothing while the counter is off.
    void Draw(vk::CommandBuffer cmdbuf, VkImage image, VkFormat format, VkExtent2D extent);

private:
    /// The numbers change at most twice a second, so a slot is used again after four seconds. No
    /// command that reads it is still running by then.
    static constexpr u32 NumSlots = 8;

    void Upload(u32 scale);

    const MemoryAllocator& memory_allocator;
    PictureRates rates;
    vk::Buffer buffer;
    u32 buffer_scale{};
    u32 slot{};
    u32 width{};
    u32 height{};
};

} // namespace Vulkan
