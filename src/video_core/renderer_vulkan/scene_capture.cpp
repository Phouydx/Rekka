// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <utility>

#include "common/logging.h"
#include "video_core/renderer_vulkan/scene_capture.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

namespace Vulkan {

namespace {

/// Fewer draws than this are a menu or an effect, not a scene.
constexpr u32 MIN_DRAWS = 3;
/// After this many presents without a draw to a display image, the game writes it another way.
constexpr u64 ATTACH_TIMEOUT = 8;

void Barrier(vk::CommandBuffer cmdbuf) {
    static constexpr VkMemoryBarrier barrier{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
    };
    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           0, barrier);
}

} // Anonymous namespace

SceneCapture::SceneCapture(const Device& device_, MemoryAllocator& allocator_,
                           Scheduler& scheduler_)
    : device{device_}, allocator{allocator_}, scheduler{scheduler_} {}

SceneCapture::~SceneCapture() = default;

bool SceneCapture::LooksLikeScreen(const Draw& draw) const {
    if (display_extent.width == 0 || display_extent.height == 0 || draw.extent.height == 0) {
        return false;
    }
    // The scene is often drawn smaller than the screen, but shadow maps are square and reflections
    // are a lot smaller.
    if (draw.extent.width * 3 < display_extent.width ||
        draw.extent.height * 3 < display_extent.height) {
        return false;
    }
    const auto ratio = [](VkExtent2D extent) {
        return static_cast<float>(extent.width) / static_cast<float>(extent.height);
    };
    return std::abs(ratio(draw.extent) / ratio(display_extent) - 1.0f) < 0.1f;
}

bool SceneCapture::IsDisplayImage(VkImage image) const {
    return image != VK_NULL_HANDLE &&
           std::ranges::find(display_images, image) != display_images.end();
}

void SceneCapture::RequestTriangles(bool shared) {
    Request();
    share_triangles = shared;
    if (geometry_failed || !device.IsRayTracingSupported()) {
        return;
    }
    if (!geometry) {
        try {
            geometry.emplace(device, allocator, scheduler);
        } catch (const std::exception& exception) {
            LOG_ERROR(Render_Vulkan, "No ray tracing: {}", exception.what());
            geometry_failed = true;
            return;
        }
        geometry_depth = VK_NULL_HANDLE;
        skip_triangles = false;
    }
    requested_triangles = 8;
}

std::optional<SceneGeometry::Range> SceneCapture::ReserveTriangles(const Draw& draw,
                                                                   u32 num_triangles, bool masked) {
    if (requested_triangles == 0 || draw.depth == VK_NULL_HANDLE || draw.direction == 0 ||
        (geometry_depth != VK_NULL_HANDLE && geometry_depth != draw.depth) ||
        std::ranges::find(scene_depths, draw.depth) == scene_depths.end() ||
        !LooksLikeScreen(draw)) {
        return std::nullopt;
    }
    if (skip_triangles) {
        geometry_depth = draw.depth;
        return std::nullopt;
    }
    const auto range = geometry->Reserve(num_triangles, masked);
    if (range) {
        geometry_depth = draw.depth;
    }
    return range;
}

void SceneCapture::ReleaseTriangles() {
    if (geometry_depth == VK_NULL_HANDLE ||
        std::ranges::any_of(segments, [this](const Segment& segment) {
            return segment.info.depth == geometry_depth;
        })) {
        return;
    }
    geometry->Reset();
    geometry_depth = VK_NULL_HANDLE;
    // The last picture that was kept has its own triangles, so the next one can do without.
    skip_triangles = share_triangles && stamp != 0 && geometry->LastBuild() == stamp;
}

void SceneCapture::OnDraw(const Draw& draw, const CameraFinder::Reader& read) {
    const bool to_display = IsDisplayImage(draw.color);
    if (to_display) {
        Attach(draw.color);
    }
    if (draw.depth == VK_NULL_HANDLE || !LooksLikeScreen(draw)) {
        return;
    }
    auto it = std::ranges::find_if(
        segments, [&](const Segment& segment) { return segment.info.depth == draw.depth; });
    if (it == segments.end()) {
        segments.push_back({.info = draw, .attached = to_display});
        it = std::prev(segments.end());
    }
    ++it->draws;
    it->votes += draw.direction;
    it->last_present = present_count;
    it->info.used_extent = {
        (std::max)(it->info.used_extent.width, draw.used_extent.width),
        (std::max)(it->info.used_extent.height, draw.used_extent.height),
    };
    if (read) {
        it->camera.OnDraw(draw.constants, draw.view, read);
    }
}

void SceneCapture::Attach(VkImage color) {
    last_attach = present_count;
    if (attached_owner == color) {
        // More of the same picture, for example the interface over the scene.
        CaptureBest(false);
        if (pending_shot != NONE) {
            if (attached_shot == NONE || shots[pending_shot].score > shots[attached_shot].score) {
                if (attached_shot != NONE) {
                    shots[attached_shot].owner = VK_NULL_HANDLE;
                }
                attached_shot = pending_shot;
                shots[attached_shot].owner = color;
            }
            pending_shot = NONE;
        }
        std::erase_if(segments, [](const Segment& segment) { return !segment.attached; });
        ReleaseTriangles();
        return;
    }
    // The previous picture is complete.
    CaptureBest(true);
    CaptureBest(false);
    for (auto& shot : shots) {
        if (shot.owner == color) {
            shot.owner = VK_NULL_HANDLE;
        }
    }
    attached_owner = color;
    attached_shot = pending_shot;
    pending_shot = NONE;
    if (attached_shot != NONE) {
        shots[attached_shot].owner = color;
    }
    segments.clear();
    ReleaseTriangles();
}

void SceneCapture::OnDepthClear(VkImage depth) {
    const auto it = std::ranges::find_if(
        segments, [&](const Segment& segment) { return segment.info.depth == depth; });
    if (it == segments.end()) {
        return;
    }
    const Segment segment = *it;
    segments.erase(it);
    Capture(segment);
    ReleaseTriangles();
}

std::optional<SceneDepth> SceneCapture::OnPresent(VkImage color, VkExtent2D extent) {
    ++present_count;
    std::erase_if(retired, [this](const Retired& old) { return scheduler.IsFree(old.tick); });
    if (geometry && requested_triangles == 0) {
        // Ray tracing takes a lot of memory.
        scheduler.Finish();
        geometry.reset();
        geometry_depth = VK_NULL_HANDLE;
    } else if (requested_triangles != 0) {
        --requested_triangles;
    }
    if (requested_presents == 0) {
        segments.clear();
        attached_shot = pending_shot = NONE;
        attached_owner = VK_NULL_HANDLE;
        for (auto& shot : shots) {
            if (shot.image) {
                retired.push_back(
                    {std::move(shot.image), std::move(shot.view), scheduler.CurrentTick()});
            }
            shot = {};
        }
        return std::nullopt;
    }
    --requested_presents;
    display_extent = extent;
    // Images that are no longer drawn to may be destroyed soon.
    std::erase_if(segments, [this](const Segment& segment) {
        return segment.last_present + 3 < present_count;
    });
    ReleaseTriangles();
    if (geometry_depth == VK_NULL_HANDLE && last_build + 4 < present_count) {
        // There was something else in between, such as a menu. The scene may be another one now.
        skip_triangles = false;
    }
    if (color == VK_NULL_HANDLE) {
        return std::nullopt;
    }
    if (!IsDisplayImage(color)) {
        display_images[next_display_image] = color;
        next_display_image = (next_display_image + 1) % display_images.size();
    }

    if (attached_owner == color) {
        CaptureBest(true);
        return Result(attached_shot);
    }
    if (last_attach + ATTACH_TIMEOUT < present_count) {
        // The game copies its picture to the display image instead of drawing it. Everything that
        // was drawn until now is most likely part of this picture.
        CaptureBest(false);
        if (pending_shot != NONE) {
            for (auto& shot : shots) {
                if (shot.owner == color) {
                    shot.owner = VK_NULL_HANDLE;
                }
            }
            shots[pending_shot].owner = color;
            pending_shot = NONE;
            segments.clear();
            ReleaseTriangles();
        }
    }
    int best = NONE;
    for (int i = 0; i < static_cast<int>(shots.size()); ++i) {
        if (shots[i].owner == color && (best == NONE || shots[i].stamp > shots[best].stamp)) {
            best = i;
        }
    }
    return Result(best);
}

std::optional<SceneDepth> SceneCapture::Result(int index) {
    if (index == NONE) {
        return std::nullopt;
    }
    const auto& shot = shots[index];
    const bool repeated = shot.stamp == shown_stamp;
    if (!repeated) {
        shown_stamp = shot.stamp;
        previous_camera = std::exchange(shown_camera, shot.camera);
        if (std::exchange(had_camera, shot.camera.has_value()) != had_camera) {
            LOG_INFO(Render_Vulkan, "{} the camera of the game", had_camera ? "Found" : "Lost");
        }
    }
    return SceneDepth{
        *shot.image,  *shot.view,
        shot.extent,  shot.used_extent,
        {1.0f, 1.0f}, shot.reversed,
        shot.camera,  previous_camera,
        repeated,     geometry ? geometry->Find(shot.stamp) : std::nullopt,
    };
}

void SceneCapture::CaptureBest(bool attached) {
    const Segment* best = nullptr;
    for (const auto& segment : segments) {
        if (segment.attached == attached && (!best || segment.draws > best->draws)) {
            best = &segment;
        }
    }
    if (best) {
        Capture(*best);
    }
}

void SceneCapture::Capture(const Segment& segment) {
    int& index = segment.attached ? attached_shot : pending_shot;
    if (segment.draws < MIN_DRAWS || (index != NONE && shots[index].score >= segment.draws)) {
        return;
    }
    const auto& info = segment.info;
    if (index == NONE || !Matches(shots[index], info)) {
        // Some games draw to depth buffers of several sizes, so keep an image for each of them.
        const int found = AcquireShot(info);
        if (index != NONE) {
            shots[index].owner = VK_NULL_HANDLE;
        }
        index = found;
    }
    auto& shot = shots[index];
    Allocate(shot, info.depth_format, info.extent);
    shot.used_extent = {
        info.used_extent.width ? (std::min)(info.used_extent.width, info.extent.width)
                               : info.extent.width,
        info.used_extent.height ? (std::min)(info.used_extent.height, info.extent.height)
                                : info.extent.height,
    };
    shot.reversed = segment.votes > 0;
    shot.score = segment.draws;
    shot.owner = segment.attached ? attached_owner : VK_NULL_HANDLE;
    shot.stamp = ++stamp;
    shot.camera.reset();
    if (const auto found = segment.camera.Find(camera_history)) {
        shot.camera = MakeSceneCamera(*found, shot.used_extent);
        RememberCamera(camera_history, *found);
        if (std::ranges::find(scene_depths, info.depth) == scene_depths.end()) {
            scene_depths[next_scene_depth] = info.depth;
            next_scene_depth = (next_scene_depth + 1) % scene_depths.size();
        }
        if (geometry_depth == info.depth && geometry_depth != VK_NULL_HANDLE) {
            try {
                if (skip_triangles) {
                    geometry->Share(*shot.camera, shot.stamp);
                } else {
                    geometry->Build(*shot.camera, shot.stamp);
                    last_build = present_count;
                }
            } catch (const std::exception& exception) {
                LOG_ERROR(Render_Vulkan, "Ray tracing stopped: {}", exception.what());
                geometry_failed = true;
            }
        }
    }

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([source = info.depth, layers = info.depth_layers, target = *shot.image,
                      extent = info.extent](vk::CommandBuffer cmdbuf) {
        const VkImageCopy copy{
            .srcSubresource = layers,
            .srcOffset = {},
            .dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
            .dstOffset = {},
            .extent = {extent.width, extent.height, 1},
        };
        Barrier(cmdbuf);
        cmdbuf.CopyImage(source, VK_IMAGE_LAYOUT_GENERAL, target, VK_IMAGE_LAYOUT_GENERAL, copy);
        Barrier(cmdbuf);
    });
}

bool SceneCapture::Matches(const Shot& shot, const Draw& info) {
    return shot.image && shot.format == info.depth_format &&
           shot.extent.width == info.extent.width && shot.extent.height == info.extent.height;
}

int SceneCapture::AcquireShot(const Draw& info) {
    int empty = NONE;
    int oldest = NONE;
    int matching = NONE;
    u32 num_matching = 0;
    for (int i = 0; i < static_cast<int>(shots.size()); ++i) {
        if (i == attached_shot || i == pending_shot) {
            continue;
        }
        if (!shots[i].image) {
            if (empty == NONE) {
                empty = i;
            }
            continue;
        }
        if (oldest == NONE || shots[i].stamp < shots[oldest].stamp) {
            oldest = i;
        }
        if (Matches(shots[i], info)) {
            ++num_matching;
            if (matching == NONE || shots[i].stamp < shots[matching].stamp) {
                matching = i;
            }
        }
    }
    // Keep separate slots per depth format (e.g. D16 and D32) so alternating passes never thrash
    // synchronous 4K image allocations on the render thread.
    if (num_matching >= 3) {
        return matching;
    }
    if (empty != NONE) {
        return empty;
    }
    return num_matching >= 2 ? matching : oldest;
}

void SceneCapture::Allocate(Shot& shot, VkFormat format, VkExtent2D extent) {
    if (shot.image && shot.format == format && shot.extent.width == extent.width &&
        shot.extent.height == extent.height) {
        return;
    }
    if (shot.image) {
        retired.push_back({std::move(shot.image), std::move(shot.view), scheduler.CurrentTick()});
    }
    shot.format = format;
    shot.extent = extent;
    shot.view.reset();
    shot.image = allocator.CreateImage({
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {extent.width, extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                 VK_IMAGE_USAGE_SAMPLED_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    });
    shot.view = device.GetLogical().CreateImageView({
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .image = *shot.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .components{},
        .subresourceRange{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
    });
    const bool has_stencil = format == VK_FORMAT_D24_UNORM_S8_UINT ||
                             format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
                             format == VK_FORMAT_D16_UNORM_S8_UINT;
    const VkImageAspectFlags aspects =
        VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([image = *shot.image, aspects](vk::CommandBuffer cmdbuf) {
        const VkImageMemoryBarrier barrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange{aspects, 0, 1, 0, 1},
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                               VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, barrier);
    });
    LOG_INFO(Render_Vulkan, "Keeping scene depth, {}x{} format {}", extent.width, extent.height,
             static_cast<u32>(format));
}

} // namespace Vulkan
