// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <boost/container/deque.hpp>

#include "common/common_types.h"
#include "common/polyfill_thread.h"
#include "video_core/renderer_vulkan/frame_counter.h"
#include "video_core/renderer_vulkan/rl_motion_clock.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Core::Frontend {
class EmuWindow;
} // namespace Core::Frontend

namespace Vulkan {

class Device;
class RLMotion;
class RLMotionScene;
class Scheduler;
class Swapchain;
struct MotionScene;

struct Frame {
    u32 width;
    u32 height;
    u32 index;
    vk::Image image;
    vk::ImageView image_view;
    vk::ImageView storage_view;
    vk::Framebuffer framebuffer;
    vk::CommandBuffer cmdbuf;
    vk::Semaphore render_ready;
    vk::Fence present_done;
    bool storage_capable{};
    s64 queued_at_ns{}; ///< When the game queued the newest frame in this image.
    u64 latency_frame_id{};
    std::chrono::steady_clock::time_point finished_at{};

    // What RL-Motion knows about the game picture in this frame.
    vk::Image scene;
    vk::ImageView scene_view;
    VkExtent2D scene_extent{};
    bool has_depth{};
    bool has_hud{};
    std::optional<std::array<double, 16>> camera{};
};

class PresentManager {
public:
    PresentManager(const vk::Instance& instance,
                   Core::Frontend::EmuWindow& render_window,
                   const Device& device,
                   MemoryAllocator& memory_allocator,
                   Scheduler& scheduler,
                   Swapchain& swapchain,
                   vk::SurfaceKHR& surface);
    ~PresentManager();

    /// Returns the last used presentation frame
    Frame* GetRenderFrame();

    /// Pushes a frame for presentation
    void Present(Frame* frame);

    /// Begins driver-paced low-latency timing for the next frame right after presenting the current
    /// one, so Reflex paces between frames rather than sleeping mid-frame inside Composite.
    void PrepareNextFrame();

    /// Recreates the present frame to match the provided parameters
    void RecreateFrame(Frame* frame, u32 width, u32 height, VkFormat image_view_format,
                       VkRenderPass rd, bool storage);

    [[nodiscard]] bool NeedsStorage(const Frame* frame, bool required) const;

    /// Returns true when RL-Motion wants to know the depth, the camera and the interface of the game
    /// picture in a frame. It has no use for them in screenshots, which are drawn to frames of their
    /// own.
    bool WantsScene(const Frame* frame) const;

    /// Gives RL-Motion what is known about the game picture in a frame. Call it between
    /// GetRenderFrame and Present, outside of a render pass.
    void AttachScene(Frame* frame, const MotionScene& scene);

    /// Waits for the present thread to finish presenting all queued frames.
    void WaitPresent();

    /// How many additional frames can be queued without stalling the render thread
    [[nodiscard]] size_t MaxExtraFrames() const;

    [[nodiscard]] std::size_t SwapchainImageCount() const { return swapchain_image_count; }
    [[nodiscard]] VkFormat SwapchainImageFormat() const { return swapchain_image_format; }

    /// Returns how many frames RL-Motion has drawn so far.
    u64 MotionFramesDrawn() const {
        return motion_drawn.load();
    }

private:
    void PresentThread(std::stop_token token);

    void CopyToSwapchain(Frame* frame);

    void CopyToSwapchainImpl(Frame* frame);

    /// Returns false when there is nothing to show pictures on, or the thread has to stop.
    bool RecreateSwapchain(Frame* frame);

    /// Lets go of a finished frame that can't be shown.
    void DropFrame(Frame* frame, VkFence fence);

    /// Presents a finished frame, together with the frames RL-Motion draws before it.
    void PresentWithMotion(Frame* frame);

    /// Hands a finished frame to RL-Motion. Returns what signals the end of the work on it.
    const vk::Fence& CaptureMotion(Frame* frame);

    /// Copies a finished frame to the swapchain, or a drawn one when a phase is given.
    void PresentMotionPicture(Frame* frame, std::optional<float> phase);

    /// Gets ready to draw pictures between frames. Only for the thread that renders.
    void EnableMotion();

    /// Returns the refresh rate of the display that shows the game, in Hz.
    double GetRefreshRate();

    void DiscardFrame(Frame* frame);

    void SetImageCount();

private:
    /// Commands of RL-Motion that can be in flight at the same time as others.
    struct MotionCommands {
        vk::CommandBuffer cmdbuf;
        vk::Fence done;
    };

    /// Returns recording commands, once their previous use is finished.
    vk::CommandBuffer BeginMotionCommands(MotionCommands& commands);
    MotionCommands MakeMotionCommands();

    const vk::Instance& instance;
    Core::Frontend::EmuWindow& render_window;
    const Device& device;
    MemoryAllocator& memory_allocator;
    Scheduler& scheduler;
    Swapchain& swapchain;
    vk::SurfaceKHR& surface;
    vk::CommandPool cmdpool;
    std::vector<Frame> frames; ///< The last ones are only used by RL-Motion
    std::size_t used_frames{}; ///< How many frames go around, only used by the thread that renders
    boost::container::deque<Frame*> present_queue;
    boost::container::deque<Frame*> free_queue;
    std::condition_variable_any frame_cv;
    std::condition_variable free_cv;
    std::mutex swapchain_mutex;
    std::mutex queue_mutex;
    std::mutex free_mutex;
    bool blit_supported;
    bool storage_supported;
    bool use_present_thread;
    std::atomic<std::size_t> image_count{};
    std::atomic<std::size_t> swapchain_image_count{};
    std::atomic<VkFormat> swapchain_image_format{};
    std::atomic<u64> pending_latency_frame_id{0};
    FrameCounter frame_counter; ///< Only used by the thread that presents

    // RL-Motion. Only used by the present thread.
    std::atomic<bool> use_motion{}; ///< Stays on once it was needed
    bool motion_presents{};         ///< Which of the two ways showed the last frame
    bool motion_frame_waited{};
    RLMotionClock motion_clock;
    RLMotionBacklog motion_backlog;
    bool motion_skip{}; ///< Show one picture less for the next frame
    std::chrono::duration<double> motion_taken{};
    std::vector<MotionCommands> motion_copies;
    std::array<MotionCommands, 3> motion_captures;
    std::size_t motion_capture_index{};
    std::unique_ptr<RLMotion> motion;
    std::unique_ptr<RLMotionScene> motion_scene; ///< Only used by the thread that renders
    double refresh_rate{};
    std::chrono::steady_clock::time_point refresh_rate_checked{};
    std::chrono::steady_clock::time_point motion_reported{};
    u64 motion_frames{};
    u64 motion_drawn_reported{};
    std::atomic<u64> motion_drawn{};

    std::stop_token present_stop; ///< Only used by the present thread
    // Last, so that it stops before anything it uses goes away.
    std::jthread present_thread;
};

} // namespace Vulkan
