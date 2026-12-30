// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>

#include "common/logging.h"
#include "common/redline.h"
#include "common/rl_latency.h"
#include "common/rl_xray.h"
#include "common/settings.h"
#include "common/thread.h"
#include "core/frontend/emu_window.h"
#ifdef HAS_LSFG
#include "video_core/renderer_vulkan/present/lsfg_common.h"
#endif
#include "video_core/renderer_vulkan/present/rl_motion.h"
#include "video_core/renderer_vulkan/present/rl_motion_scene.h"
#include "video_core/renderer_vulkan/vk_present_manager.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_surface.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Vulkan {


namespace {

constexpr size_t MAX_FRAMES_IN_FLIGHT = 7;
constexpr u32 MAX_PRESENT_ATTEMPTS = 3;
#ifdef HAS_LSFG
static_assert(MAX_FRAMES_IN_FLIGHT <= LSFG_MAX_TARGETS);
#endif

bool CanStoreToFrame(const vk::PhysicalDevice& physical_device, VkFormat format) {
#ifdef HAS_LSFG
    const VkFormatProperties props{physical_device.GetFormatProperties(format)};
    return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0;
#else
    return false;
#endif
}

bool CanBlitToSwapchain(const vk::PhysicalDevice& physical_device, VkFormat format) {
    const VkFormatProperties props{physical_device.GetFormatProperties(format)};
    return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT);
}

[[nodiscard]] VkImageSubresourceLayers MakeImageSubresourceLayers() {
    return VkImageSubresourceLayers{
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
}

[[nodiscard]] VkImageBlit MakeImageBlit(s32 frame_width, s32 frame_height, s32 swapchain_width,
                                        s32 swapchain_height) {
    return VkImageBlit{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffsets =
            {
                {
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                {
                    .x = frame_width,
                    .y = frame_height,
                    .z = 1,
                },
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffsets =
            {
                {
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                {
                    .x = swapchain_width,
                    .y = swapchain_height,
                    .z = 1,
                },
            },
    };
}

[[nodiscard]] VkImageCopy MakeImageCopy(u32 frame_width, u32 frame_height, u32 swapchain_width,
                                        u32 swapchain_height) {
    return VkImageCopy{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffset =
            {
                .x = 0,
                .y = 0,
                .z = 0,
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffset =
            {
                .x = 0,
                .y = 0,
                .z = 0,
            },
        .extent =
            {
                .width = (std::min)(frame_width, swapchain_width),
                .height = (std::min)(frame_height, swapchain_height),
                .depth = 1,
            },
    };
}

/// How long to wait for the graphics card to finish a frame, in nanoseconds.
constexpr u64 LongestMotionWait = 100'000'000;

/// Most pictures to show per finished frame with the current RL-Motion setting.
[[nodiscard]] u32 MotionLimit() {
    // Drawn pictures hold frames back, which is what low latency mode avoids.
    if (Settings::LowLatencyActive()) {
        return 1;
    }
    switch (Settings::values.rl_motion.GetValue()) {
    case Settings::RLMotionMode::Double:
        return 2;
    case Settings::RLMotionMode::Triple:
        return 3;
    case Settings::RLMotionMode::Quadruple:
        return 4;
    case Settings::RLMotionMode::MatchDisplay:
        return RLMotionClock::MaxPictures;
    case Settings::RLMotionMode::TargetFps:
        return RLMotionClock::MaxPictures;
    case Settings::RLMotionMode::Off:
    default:
        return 1;
    }
}

[[nodiscard]] double EffectiveMotionRate(double display_hz) {
    if (Settings::values.rl_motion.GetValue() == Settings::RLMotionMode::TargetFps) {
        return std::clamp<double>(Settings::values.rl_motion_target_fps.GetValue(), 30.0, 360.0);
    }
    return display_hz;
}

[[nodiscard]] VkImageMemoryBarrier MakeImageBarrier(VkImage image, VkAccessFlags src_access,
                                                    VkAccessFlags dst_access,
                                                    VkImageLayout old_layout,
                                                    VkImageLayout new_layout) {
    return VkImageMemoryBarrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
        .oldLayout = old_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = VK_REMAINING_ARRAY_LAYERS,
        },
    };
}

} // Anonymous namespace

PresentManager::PresentManager(const vk::Instance& instance_,
                               Core::Frontend::EmuWindow& render_window_,
                               const Device& device_,
                               MemoryAllocator& memory_allocator_,
                               Scheduler& scheduler_,
                               Swapchain& swapchain_,
                               vk::SurfaceKHR& surface_)
    : instance{instance_}
    , render_window{render_window_}
    , device{device_}
    , memory_allocator{memory_allocator_}
    , scheduler{scheduler_}
    , swapchain{swapchain_}
    , surface{surface_}
    , blit_supported{CanBlitToSwapchain(device.GetPhysical(), swapchain.GetImageViewFormat())}
    , storage_supported{CanStoreToFrame(device.GetPhysical(), swapchain.GetImageFormat())}
    , use_present_thread{Settings::values.async_presentation.GetValue()}
    , frame_counter{memory_allocator_}
{
    SetImageCount();

    auto& dld = device.GetLogical();
    cmdpool = dld.CreateCommandPool({
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags =
            VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = device.GetGraphicsFamily(),
    });
    used_frames = image_count;
    // RL-Motion holds on to a frame while it shows the pictures before it. The user can switch it on
    // at any time, so its frames wait here. They have no images until they are used.
    const std::size_t frame_count = image_count + 2;
    auto cmdbuffers = cmdpool.Allocate(frame_count);

    frames.resize(frame_count);
    for (u32 i = 0; i < frames.size(); i++) {
        Frame& frame = frames[i];
        frame.index = i;
        frame.cmdbuf = vk::CommandBuffer{cmdbuffers[i], device.GetDispatchLoader()};
        frame.render_ready = dld.CreateSemaphore({
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
        });
        frame.present_done = dld.CreateFence({
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
            .pNext = nullptr,
            .flags = VK_FENCE_CREATE_SIGNALED_BIT,
        });
        frame.storage_capable = storage_supported;
        if (i < used_frames) {
            free_queue.push_back(&frame);
        }
    }
    for (auto& commands : motion_captures) {
        commands = MakeMotionCommands();
    }

    if (MotionLimit() > 1) {
        // Drawn pictures are RGBA and only a blit converts them to the format of the swapchain.
        if (blit_supported) {
            EnableMotion();
        } else {
            LOG_WARNING(Render_Vulkan, "RL-Motion needs a swapchain format that supports blits");
        }
    }
    if (use_present_thread && !present_thread.joinable()) {
        present_thread = std::jthread([this](std::stop_token token) { PresentThread(token); });
    }
}

PresentManager::~PresentManager() {
    if (present_thread.joinable()) {
        present_thread.request_stop();
        present_thread.join();
    }
    // The renderer waited for the GPU before the thread stopped, so wait for its last pictures.
    std::scoped_lock submit_lock{scheduler.submit_mutex};
    void(device.GetLogical().WaitIdle());
}

void PresentManager::EnableMotion() {
    motion_scene = std::make_unique<RLMotionScene>(device.GetLogical(), frames.size());
    {
        std::scoped_lock lock{free_mutex};
        for (; used_frames < frames.size(); ++used_frames) {
            free_queue.push_back(&frames[used_frames]);
        }
    }
    use_motion = true;
    if (!present_thread.joinable()) {
        // Pictures are shown between frames, which must not hold up the emulation.
        use_present_thread = true;
        present_thread = std::jthread([this](std::stop_token token) { PresentThread(token); });
    }
    LOG_INFO(Render_Vulkan, "RL-Motion is on, up to {} pictures per frame", MotionLimit());
}

Frame* PresentManager::GetRenderFrame() {
    const RL::XRay::RenderWait xray;
    if (!use_motion && blit_supported && MotionLimit() > 1) {
        EnableMotion();
    }
    // Wait for a free presentation frame. Under driver pacing keep at most one frame queued on the
    // present thread so rendering overlaps presentation instead of draining the whole pipeline.
    Frame* frame = nullptr;
    {
        std::unique_lock lock{free_mutex};
        if (swapchain.DriverPacing() && use_present_thread && used_frames > 1) {
            free_cv.wait(lock, [this] { return free_queue.size() + 1 >= used_frames; });
        } else {
            free_cv.wait(lock, [this] { return !free_queue.empty(); });
        }
        frame = free_queue.front();
        free_queue.pop_front();
    }

    // Wait for the presentation to be finished so all frame resources are free
    frame->present_done.Wait();
    frame->present_done.Reset();
    frame->latency_frame_id =
        swapchain.DriverPacing() ? pending_latency_frame_id.exchange(0) : 0;
    frame->has_depth = false;
    frame->has_hud = false;
    frame->camera.reset();

    return frame;
}

void PresentManager::Present(Frame* frame) {
    if (use_present_thread) {
        // The present thread must not see the frame before its commands are submitted.
        scheduler.RecordOrdered([this, frame](vk::CommandBuffer) {
            frame->finished_at = std::chrono::steady_clock::now();
            std::unique_lock lock{queue_mutex};
            present_queue.push_back(frame);
            frame_cv.notify_one();
        });
        if (Settings::ActiveResponse() != Settings::RLResponse::Existing ||
            Settings::LowLatencyActive()) {
            scheduler.DispatchWork();
        }
    } else {
        scheduler.WaitWorker();
        CopyToSwapchain(frame);
        free_queue.push_back(frame);
    }
}

size_t PresentManager::MaxExtraFrames() const {
    return image_count - 1;
}

bool PresentManager::NeedsStorage(const Frame* frame, bool required) const {
    return required && frame->storage_capable && !frame->storage_view;
}

void PresentManager::PrepareNextFrame() {
    if (!swapchain.DriverPacing()) {
        pending_latency_frame_id.store(0);
        return;
    }
    const RL::XRay::RenderWait xray;
    pending_latency_frame_id.store(swapchain.BeginLowLatencyFrame());
}

bool PresentManager::WantsScene(const Frame* frame) const {
    return use_motion && MotionLimit() > 1 &&
           std::ranges::any_of(frames, [frame](const Frame& own) { return &own == frame; });
}

void PresentManager::AttachScene(Frame* frame, const MotionScene& scene) {
    const bool has_depth =
        scene.depth && scene.extent.width != 0 && scene.extent.height != 0;
    const bool has_hud = scene.picture && scene.picture_without_hud;
    if (!WantsScene(frame) || (!has_depth && !has_hud)) {
        return;
    }
    // RL-Motion looks at this at half the size of the frame.
    const VkExtent2D extent{(frame->width + 1) / 2, (frame->height + 1) / 2};
    if (!frame->scene || frame->scene_extent.width != extent.width ||
        frame->scene_extent.height != extent.height) {
        frame->scene_view.reset();
        frame->scene = memory_allocator.CreateImage({
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = RLMotion::SceneFormat,
            .extent = {.width = extent.width, .height = extent.height, .depth = 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        });
        frame->scene_view = device.GetLogical().CreateImageView({
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .image = *frame->scene,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = RLMotion::SceneFormat,
            .components{},
            .subresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        });
        frame->scene_extent = extent;
    }
    const std::size_t index = static_cast<std::size_t>(frame - frames.data());
    motion_scene->Update(index, scene, *frame->scene_view);
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([this, index, scene, image = *frame->scene, extent](
                         vk::CommandBuffer cmdbuf) {
        motion_scene->Draw(cmdbuf, index, scene, image, extent);
    });
    frame->has_depth = has_depth;
    frame->has_hud = has_hud;
    frame->camera = has_depth ? RLMotionScene::FrameCamera(scene) : std::nullopt;
}

void PresentManager::RecreateFrame(Frame* frame, u32 width, u32 height, VkFormat image_view_format,
                                   VkRenderPass rd, bool storage) {
    auto& dld = device.GetLogical();

    frame->width = width;
    frame->height = height;

    const bool with_storage = storage && frame->storage_capable;
    VkImageUsageFlags storage_usage = 0;
    if (with_storage) {
        storage_usage = VK_IMAGE_USAGE_STORAGE_BIT;
    }

    frame->image = memory_allocator.CreateImage({
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = swapchain.GetImageFormat(),
        .extent =
            {
                .width = width,
                .height = height,
                .depth = 1,
            },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | storage_usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    });

    frame->image_view = dld.CreateImageView({
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .image = *frame->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = image_view_format,
        .components =
            {
                .r = VK_COMPONENT_SWIZZLE_IDENTITY,
                .g = VK_COMPONENT_SWIZZLE_IDENTITY,
                .b = VK_COMPONENT_SWIZZLE_IDENTITY,
                .a = VK_COMPONENT_SWIZZLE_IDENTITY,
            },
        .subresourceRange =
            {
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
    });

    frame->storage_view = vk::ImageView{};
    if (with_storage) {
        frame->storage_view = dld.CreateImageView({
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .image = *frame->image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = swapchain.GetImageFormat(),
            .components =
                {
                    .r = VK_COMPONENT_SWIZZLE_IDENTITY,
                    .g = VK_COMPONENT_SWIZZLE_IDENTITY,
                    .b = VK_COMPONENT_SWIZZLE_IDENTITY,
                    .a = VK_COMPONENT_SWIZZLE_IDENTITY,
                },
            .subresourceRange =
                {
                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = 1,
                },
        });
    }

    const VkImageView image_view{*frame->image_view};
    frame->framebuffer = dld.CreateFramebuffer({
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .renderPass = rd,
        .attachmentCount = 1,
        .pAttachments = &image_view,
        .width = width,
        .height = height,
        .layers = 1,
    });
}

void PresentManager::WaitPresent() {
    if (!use_present_thread) {
        return;
    }

    // Wait for the present queue to be empty
    {
        std::unique_lock queue_lock{queue_mutex};
        frame_cv.wait(queue_lock, [this] { return present_queue.empty(); });
    }

    // The above condition will be satisfied when the last frame is taken from the queue.
    // To ensure that frame has been presented as well take hold of the swapchain
    // mutex.
    std::scoped_lock swapchain_lock{swapchain_mutex};
}

void PresentManager::PresentThread(std::stop_token token) {
    Common::SetCurrentThreadName("VulkanPresent");
    Common::SetCurrentThreadPriority(Common::ThreadPriority::High);
    Common::SetCurrentThreadToPerformanceCores();
    present_stop = token;
    while (!token.stop_requested()) {
        std::unique_lock lock{queue_mutex};
        // Wait for presentation frames
        frame_cv.wait(lock, token, [this] { return !present_queue.empty(); });
        if (!token.stop_requested()) {
            // Take the frame and notify anyone waiting
            Frame* frame = present_queue.front();
            present_queue.pop_front();
            frame_cv.notify_one();

            // By exchanging the lock ownership we take the swapchain lock
            // before the queue lock goes out of scope. This way the swapchain
            // lock in WaitPresent is guaranteed to occur after here.
            void(std::exchange(lock, std::unique_lock{swapchain_mutex}));
            const bool with_motion = use_motion && MotionLimit() > 1;
            if (std::exchange(motion_presents, with_motion) != with_motion) {
                // Both ways use the semaphores of the swapchain, and wait for them differently.
                std::scoped_lock submit_lock{scheduler.submit_mutex};
                void(device.GetLogical().WaitIdle());
                if (motion) {
                    motion->Reset();
                }
            }
            if (with_motion) {
                PresentWithMotion(frame);
            } else {
                CopyToSwapchain(frame);
            }

            // Free the frame for reuse
            std::scoped_lock fl{free_mutex};
            free_queue.push_back(frame);
            free_cv.notify_one();
        }
    }
}

bool PresentManager::RecreateSwapchain(Frame* frame) {
    if (present_stop.stop_requested()) {
        return false;
    }
    {
        // Pictures can still be waiting to be shown, and their semaphores are about to go away.
        std::scoped_lock submit_lock{scheduler.submit_mutex};
        void(device.GetLogical().WaitIdle());
    }
    if (!swapchain.Create(*surface, frame->width, frame->height)) { // Pass raw pointer
        return false;
    }
    SetImageCount();
    pending_latency_frame_id.store(0);
    return true;
}

void PresentManager::DropFrame(Frame* frame, VkFence fence) {
    static constexpr VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const VkSubmitInfo submit_info{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreCount = 1U,
        .pWaitSemaphores = frame->render_ready.address(),
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 0,
        .pCommandBuffers = nullptr,
        .signalSemaphoreCount = 0,
        .pSignalSemaphores = nullptr,
    };
    std::scoped_lock submit_lock{scheduler.submit_mutex};
    vk::Check(device.GetGraphicsQueue().Submit(submit_info, fence));
}

void PresentManager::SetImageCount() {
    // We cannot have more than 7 images in flight at any given time.
    // FRAMES_IN_FLIGHT is 8, and the cache TICKS_TO_DESTROY is 8.
    // Mali drivers will give us 6.
#ifdef HAS_LSFG
    const size_t generations = Settings::FrameGenMaxGenerations();
    const size_t queued_composites = Settings::values.frame_gen_queue_target.GetValue() + 1;
    image_count =
        std::clamp<size_t>((generations + 1) * queued_composites, swapchain.GetImageCount(),
                           MAX_FRAMES_IN_FLIGHT);
#else
    image_count = std::min<size_t>(swapchain.GetImageCount(), MAX_FRAMES_IN_FLIGHT);
#endif
    swapchain_image_count = swapchain.GetImageCount();
    swapchain_image_format = swapchain.GetImageFormat();
}

void PresentManager::DiscardFrame(Frame* frame) {
    static constexpr VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    const VkSemaphore render_ready = *frame->render_ready;
    const VkSubmitInfo submit_info{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreCount = 1U,
        .pWaitSemaphores = &render_ready,
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 0U,
        .pCommandBuffers = nullptr,
        .signalSemaphoreCount = 0U,
        .pSignalSemaphores = nullptr,
    };

    std::scoped_lock submit_lock{scheduler.submit_mutex};
    void(device.GetGraphicsQueue().Submit(submit_info, *frame->present_done));
}

void PresentManager::CopyToSwapchain(Frame* frame) {
    bool requires_recreation = false;

    for (u32 attempt = 0; attempt < MAX_PRESENT_ATTEMPTS; ++attempt) {
        try {
            // Recreate surface and swapchain if needed.
            if (requires_recreation) {
#ifdef __ANDROID__
                surface = CreateSurface(instance, render_window.GetWindowInfo());
#endif
                RecreateSwapchain(frame);
            }

            // Draw to swapchain.
            return CopyToSwapchainImpl(frame);
        } catch (const vk::Exception& except) {
            if (except.GetResult() != VK_ERROR_SURFACE_LOST_KHR) {
                throw;
            }

            requires_recreation = true;
        }
    }

    DiscardFrame(frame);
}

void PresentManager::CopyToSwapchainImpl(Frame* frame) {

    // If the size of the incoming frames has changed, recreate the swapchain
    // to account for that.
    const bool is_suboptimal = swapchain.NeedsRecreation();
    const bool size_changed =
        swapchain.GetWidth() != frame->width || swapchain.GetHeight() != frame->height;
    if ((is_suboptimal || size_changed) && !RecreateSwapchain(frame)) {
        return DropFrame(frame, *frame->present_done);
    }

    while (swapchain.AcquireNextImage(true, GetRefreshRate())) {
        if (!RecreateSwapchain(frame)) {
            return DropFrame(frame, *frame->present_done);
        }
    }

    const vk::CommandBuffer cmdbuf{frame->cmdbuf};
    cmdbuf.Begin({
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    });

    const VkImage image{swapchain.CurrentImage()};
    const VkExtent2D extent = swapchain.GetExtent();
    const std::array pre_barriers{
        VkImageMemoryBarrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
        },
        VkImageMemoryBarrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = *frame->image,
            .subresourceRange{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
        },
    };
    const std::array post_barriers{
        VkImageMemoryBarrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
        },
        VkImageMemoryBarrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = *frame->image,
            .subresourceRange{
                .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
        },
    };

    cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER, VK_PIPELINE_STAGE_TRANSFER_BIT, {},
                           {}, {}, pre_barriers);

    if (blit_supported) {
        cmdbuf.BlitImage(*frame->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         MakeImageBlit(frame->width, frame->height, extent.width, extent.height),
                         VK_FILTER_LINEAR);
    } else {
        cmdbuf.CopyImage(*frame->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         MakeImageCopy(frame->width, frame->height, extent.width, extent.height));
    }

    frame_counter.Draw(cmdbuf, image, swapchain.GetImageFormat(), extent);

    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, {},
                           {}, {}, post_barriers);

    cmdbuf.End();

    const VkSemaphore present_semaphore = swapchain.CurrentPresentSemaphore();
    const VkSemaphore render_semaphore = swapchain.CurrentRenderSemaphore();
    const std::array wait_semaphores = {present_semaphore, *frame->render_ready};

    static constexpr std::array<VkPipelineStageFlags, 2> wait_stage_masks{
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
    };

    const VkSubmitInfo submit_info{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreCount = 2U,
        .pWaitSemaphores = wait_semaphores.data(),
        .pWaitDstStageMask = wait_stage_masks.data(),
        .commandBufferCount = 1,
        .pCommandBuffers = cmdbuf.address(),
        .signalSemaphoreCount = 1U,
        .pSignalSemaphores = &render_semaphore,
    };

    // Submit the image copy/blit to the swapchain
    {
        std::scoped_lock submit_lock{scheduler.submit_mutex};
        switch (const VkResult result =
                    device.GetGraphicsQueue().Submit(submit_info, *frame->present_done)) {
        case VK_SUCCESS:
            break;
        case VK_ERROR_DEVICE_LOST:
            device.ReportLoss();
            [[fallthrough]];
        default:
            vk::Check(result);
            break;
        }
    }

    // Present
    swapchain.Mark(VK_LATENCY_MARKER_RENDERSUBMIT_END_NV, frame->latency_frame_id);
    swapchain.Present(render_semaphore, frame->latency_frame_id);
    RL::Latency::meter.RecordPresent(frame->queued_at_ns);
    // A frame that repeats an old picture, for a moving overlay, is not a new one.
    if (frame->queued_at_ns != 0) {
        frame_counter.CountFrame();
        frame_counter.CountPicture();
    }
}

PresentManager::MotionCommands PresentManager::MakeMotionCommands() {
    const auto buffers = cmdpool.Allocate(1);
    return {
        .cmdbuf = vk::CommandBuffer{buffers[0], device.GetDispatchLoader()},
        .done = device.GetLogical().CreateFence({
            .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
            .pNext = nullptr,
            .flags = VK_FENCE_CREATE_SIGNALED_BIT,
        }),
    };
}

vk::CommandBuffer PresentManager::BeginMotionCommands(MotionCommands& commands) {
    commands.done.Wait();
    commands.cmdbuf.Begin({
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    });
    return commands.cmdbuf;
}

double PresentManager::GetRefreshRate() {
    constexpr double fallback = 60.0;
    const auto now = std::chrono::steady_clock::now();
    if (refresh_rate > 0.0 && now - refresh_rate_checked < std::chrono::seconds{2}) {
        return refresh_rate;
    }
    refresh_rate_checked = now;
    refresh_rate = fallback;
#ifdef _WIN32
    const auto window = static_cast<HWND>(render_window.GetWindowInfo().render_surface);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (window != nullptr &&
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info) &&
        EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) &&
        mode.dmDisplayFrequency > 1) {
        const DWORD frequency = mode.dmDisplayFrequency;
        // Windows rounds 59.94 Hz and its multiples down.
        refresh_rate = frequency % 10 == 9 ? (frequency + 1) * 1000.0 / 1001.0 : frequency;
    }
#endif
    return refresh_rate;
}

void PresentManager::PresentWithMotion(Frame* frame) {
    motion_frame_waited = false;
    // The driver's low latency mode counts one picture per frame.
    const u32 limit = swapchain.DriverPacing() ? 1 : MotionLimit();
    const double display_hz = GetRefreshRate();
    const double target_rate = EffectiveMotionRate(display_hz);
    auto plan = motion_clock.Next(frame->finished_at, target_rate, limit);
    const bool track = limit > 1 && !plan.idle;
    if (motion && (!track || plan.gap)) {
        motion->Reset();
    }
    // With VSync the display already spaces the pictures, and queueing them early is safer.
    const bool target_exceeds_display = target_rate > display_hz + 0.5;
    const bool display_paces =
        plan.fills_display && swapchain.DisplayPacing() && !target_exceeds_display;
    bool draw = false;
    auto ready = frame->finished_at;
    if (track) {
        const vk::Fence& captured = CaptureMotion(frame);
        if (motion->Ready() && !display_paces) {
            // So far the frame only exists as commands, and a busy graphics card gets to them at a
            // different time for every frame. Go by when it was really finished.
            if (captured.Wait(LongestMotionWait) == VK_SUCCESS) {
                ready = std::chrono::steady_clock::now();
            }
        }
        // When the display can't keep up, show finished frames only.
        std::scoped_lock lock{queue_mutex};
        draw = motion->Ready() && present_queue.empty();
    }
    if (!draw) {
        plan.count = 1;
        plan.phases[0] = 1.0f;
        plan.spacing = {};
    }
    motion_clock.Schedule(plan, ready);

    if (frame->queued_at_ns != 0) {
        frame_counter.CountFrame();
    }

    // Leave out the first picture when too many are waiting for the display.
    const u32 skipped = std::exchange(motion_skip, false) && plan.count > 1 ? 1 : 0;
    for (u32 i = skipped; i < plan.count; ++i) {
        if (draw && !display_paces) {
            Scheduler::WaitUntilPacedDeadline(plan.first + plan.spacing * i);
        }
        const auto phase = plan.phases[i] < 1.0f ? std::optional{plan.phases[i]} : std::nullopt;
        motion_drawn += phase ? 1 : 0;
        bool requires_recreation = false;
        while (true) {
            try {
                if (requires_recreation) {
#ifdef ANDROID
                    surface = CreateSurface(instance, render_window.GetWindowInfo());
#endif
                    RecreateSwapchain(frame);
                }
                PresentMotionPicture(frame, phase);
                break;
            } catch (const vk::Exception& except) {
                if (except.GetResult() != VK_ERROR_SURFACE_LOST_KHR) {
                    throw;
                }
                requires_recreation = true;
            }
        }
    }

    // The frame is free again once everything submitted so far is done with it.
    {
        std::scoped_lock submit_lock{scheduler.submit_mutex};
        vk::Check(device.GetGraphicsQueue().Submit({}, *frame->present_done));
    }

    ++motion_frames;
    const auto now = std::chrono::steady_clock::now();
    motion_taken += now - frame->finished_at;
    if (draw && display_paces) {
        motion_skip = motion_backlog.Add(now - frame->finished_at,
                                         std::chrono::duration<double>{1.0 / target_rate},
                                         plan.count - skipped, swapchain.GetImageCount());
    } else {
        motion_backlog.Reset();
    }
    if (motion_reported == std::chrono::steady_clock::time_point{}) {
        motion_reported = now;
    } else if (const std::chrono::duration<double> elapsed = now - motion_reported;
               elapsed > std::chrono::seconds{30}) {
        LOG_INFO(Render_Vulkan,
                 "RL-Motion: {:.1f} FPS from the game, {:.1f} FPS drawn, {:.1f} ms to hand over",
                 static_cast<double>(motion_frames) / elapsed.count(),
                 static_cast<double>(motion_drawn - motion_drawn_reported) / elapsed.count(),
                 motion_taken.count() * 1000.0 / static_cast<double>(motion_frames));
        motion_taken = {};
        motion_reported = now;
        motion_frames = 0;
        motion_drawn_reported = motion_drawn;
    }
}

const vk::Fence& PresentManager::CaptureMotion(Frame* frame) {
    const VkExtent2D extent{frame->width, frame->height};
    if (!motion || motion->Extent().width != extent.width ||
        motion->Extent().height != extent.height) {
        // Nothing may still be using the old images.
        for (const auto& commands : motion_copies) {
            commands.done.Wait();
        }
        for (const auto& commands : motion_captures) {
            commands.done.Wait();
        }
        motion.reset();
        motion = std::make_unique<RLMotion>(
            device.GetLogical(),
            [this](const VkImageCreateInfo& ci) { return memory_allocator.CreateImage(ci); },
            extent);
    }

    auto& commands = motion_captures[motion_capture_index];
    motion_capture_index = (motion_capture_index + 1) % motion_captures.size();
    const vk::CommandBuffer cmdbuf = BeginMotionCommands(commands);
    cmdbuf.PipelineBarrier(
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        MakeImageBarrier(*frame->image, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                         VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
    RLMotion::Scene scene;
    if (frame->has_depth || frame->has_hud) {
        // The next use discards this image, so its layout does not have to be put back.
        cmdbuf.PipelineBarrier(
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
            MakeImageBarrier(*frame->scene, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
        scene = {
            .image = *frame->scene,
            .extent = frame->scene_extent,
            .has_depth = frame->has_depth,
            .has_hud = frame->has_hud,
            .camera = frame->camera,
        };
    }
    motion->Capture(cmdbuf, *frame->image, extent, scene);
    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                           MakeImageBarrier(*frame->image, 0, VK_ACCESS_MEMORY_READ_BIT,
                                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                            VK_IMAGE_LAYOUT_GENERAL));
    cmdbuf.End();

    static constexpr VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    const VkSubmitInfo submit_info{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreCount = 1U,
        .pWaitSemaphores = frame->render_ready.address(),
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1,
        .pCommandBuffers = cmdbuf.address(),
        .signalSemaphoreCount = 0,
        .pSignalSemaphores = nullptr,
    };
    commands.done.Reset();
    std::scoped_lock submit_lock{scheduler.submit_mutex};
    const VkResult result = device.GetGraphicsQueue().Submit(submit_info, *commands.done);
    if (result == VK_ERROR_DEVICE_LOST) {
        device.ReportLoss();
    }
    vk::Check(result);
    motion_frame_waited = true;
    return commands.done;
}

void PresentManager::PresentMotionPicture(Frame* frame, std::optional<float> phase) {
    const auto drop_frame = [this, frame] {
        if (!motion_frame_waited) {
            DropFrame(frame, VK_NULL_HANDLE);
            motion_frame_waited = true;
        }
    };
    if ((swapchain.NeedsRecreation() || swapchain.GetWidth() != frame->width ||
         swapchain.GetHeight() != frame->height) &&
        !RecreateSwapchain(frame)) {
        return drop_frame();
    }

    // One set of commands per acquire semaphore, so both are free again at the same time.
    const auto get_commands = [this]() -> MotionCommands& {
        while (motion_copies.size() <= swapchain.GetFrameIndex()) {
            motion_copies.push_back(MakeMotionCommands());
        }
        auto& commands = motion_copies[swapchain.GetFrameIndex()];
        commands.done.Wait();
        return commands;
    };
    get_commands();
    while (swapchain.AcquireNextImage(false)) {
        if (!RecreateSwapchain(frame)) {
            return drop_frame();
        }
        get_commands();
    }
    auto& commands = get_commands();

    const VkImage target{swapchain.CurrentImage()};
    const VkExtent2D extent = swapchain.GetExtent();
    const vk::CommandBuffer cmdbuf = BeginMotionCommands(commands);
    const VkImage source = phase ? motion->Interpolate(cmdbuf, *phase) : *frame->image;

    const std::array pre_barriers{
        MakeImageBarrier(target, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL),
        MakeImageBarrier(source, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL),
    };
    const std::array post_barriers{
        MakeImageBarrier(target, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR),
        MakeImageBarrier(source, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL),
    };
    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, {},
                           {}, {}, pre_barriers);
    cmdbuf.BlitImage(source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     MakeImageBlit(frame->width, frame->height, extent.width, extent.height),
                     VK_FILTER_LINEAR);
    frame_counter.Draw(cmdbuf, target, swapchain.GetImageFormat(), extent);
    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, {},
                           {}, {}, post_barriers);
    cmdbuf.End();

    const VkSemaphore render_semaphore = swapchain.CurrentRenderSemaphore();
    const std::array wait_semaphores = {swapchain.CurrentPresentSemaphore(), *frame->render_ready};
    static constexpr std::array<VkPipelineStageFlags, 2> wait_stage_masks{
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
    };
    const VkSubmitInfo submit_info{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreCount = motion_frame_waited ? 1U : 2U,
        .pWaitSemaphores = wait_semaphores.data(),
        .pWaitDstStageMask = wait_stage_masks.data(),
        .commandBufferCount = 1,
        .pCommandBuffers = cmdbuf.address(),
        .signalSemaphoreCount = 1U,
        .pSignalSemaphores = &render_semaphore,
    };
    commands.done.Reset();
    {
        std::scoped_lock submit_lock{scheduler.submit_mutex};
        const VkResult result = device.GetGraphicsQueue().Submit(submit_info, *commands.done);
        if (result == VK_ERROR_DEVICE_LOST) {
            device.ReportLoss();
        }
        vk::Check(result);
    }
    motion_frame_waited = true;

    swapchain.Mark(VK_LATENCY_MARKER_RENDERSUBMIT_END_NV, frame->latency_frame_id);
    swapchain.Present(render_semaphore, frame->latency_frame_id);
    if (!phase) {
        RL::Latency::meter.RecordPresent(frame->queued_at_ns);
    }
    if (phase || frame->queued_at_ns != 0) {
        frame_counter.CountPicture();
    }
}

} // namespace Vulkan
