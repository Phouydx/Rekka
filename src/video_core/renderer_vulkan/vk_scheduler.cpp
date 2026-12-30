// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <memory>
#include <ratio>
#include <mutex>
#include <thread>
#include <utility>

#include <fmt/format.h>

#include "video_core/renderer_vulkan/vk_query_cache.h"

#include "common/rl_xray.h"
#include "common/settings.h"
#include "common/thread.h"
#include "video_core/gpu_logging/gpu_logging.h"
#include "video_core/renderer_vulkan/vk_command_pool.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_master_semaphore.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_state_tracker.h"
#include "video_core/renderer_vulkan/vk_texture_cache.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#undef CreateSemaphore
#undef MemoryBarrier
#endif

namespace Vulkan {

void Scheduler::WaitUntilPacedDeadline(std::chrono::steady_clock::time_point deadline) noexcept {
    using Clock = std::chrono::steady_clock;
    constexpr auto spin_window = std::chrono::microseconds{2000};
    constexpr auto pause_window = std::chrono::microseconds{200};
    const RL::XRay::RenderWait xray;

#ifdef _WIN32
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
    struct HighResTimer {
        HighResTimer() noexcept {
            handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_ALL_ACCESS);
        }
        ~HighResTimer() {
            if (handle != nullptr) {
                CloseHandle(handle);
            }
        }
        HighResTimer(const HighResTimer&) = delete;
        HighResTimer& operator=(const HighResTimer&) = delete;

        HANDLE handle{nullptr};
    };
    thread_local HighResTimer timer;
    for (auto now = Clock::now(); now < deadline - spin_window; now = Clock::now()) {
        if (timer.handle != nullptr) {
            const auto sleep_100ns = std::chrono::duration_cast<std::chrono::duration<s64, std::ratio<1, 10000000>>>(deadline - spin_window - now).count();
            if (sleep_100ns > 0) {
                LARGE_INTEGER due{};
                due.QuadPart = -sleep_100ns;
                if (SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE)) {
                    WaitForSingleObject(timer.handle, INFINITE);
                } else {
                    std::this_thread::sleep_until(deadline - spin_window);
                }
            }
        } else {
            std::this_thread::sleep_until(deadline - spin_window);
        }
    }
#else
    if (Clock::now() < deadline - spin_window) {
        std::this_thread::sleep_until(deadline - spin_window);
    }
#endif

    for (auto now = Clock::now(); now < deadline; now = Clock::now()) {
        if (deadline - now > pause_window) {
            std::this_thread::yield();
        } else {
#if defined(_M_X64) || defined(__x86_64__)
            _mm_pause();
#else
            std::this_thread::yield();
#endif
        }
    }
}

void Scheduler::CommandChunk::ExecuteAll(vk::CommandBuffer cmdbuf,
                                         vk::CommandBuffer upload_cmdbuf) {
    auto command = first;
    while (command != nullptr) {
        auto next = command->GetNext();
        command->Execute(cmdbuf, upload_cmdbuf);
        command->~Command();
        command = next;
    }
    submit = false;
    command_offset = 0;
    first = nullptr;
    last = nullptr;
}

namespace {
constexpr size_t NUM_RECORDERS = 3;
/// Splitting costs a render pass restart and sending all state again, so do it only when the
/// recording threads are this many chunks behind and the segment is worth it.
constexpr size_t SPLIT_BACKLOG = 6;
constexpr u32 SPLIT_DRAWS_OUTSIDE_PASS = 128;
constexpr u32 SPLIT_DRAWS_INSIDE_PASS = 384;

struct RecorderIdle {
    RL::XRay::Scope scope{RL::XRay::Part::WorkerIdle};
};
} // Anonymous namespace

thread_local Scheduler::Recording* Scheduler::current_recording = nullptr;

Scheduler::Scheduler(const Device& device_, StateTracker& state_tracker_)
    : device{device_}, state_tracker{state_tracker_},
      master_semaphore{std::make_unique<MasterSemaphore>(device)},
      command_pool{std::make_unique<CommandPool>(*master_semaphore, device)}, gpu_timer{device} {

    AcquireNewChunk();
    RL::XRay::SetHasWorker(true);
    if (Settings::values.rl_multicore.GetValue() && std::thread::hardware_concurrency() >= 8) {
        submit_pool = std::make_unique<CommandPool>(*master_semaphore, device);
        for (size_t i = 0; i < NUM_RECORDERS; ++i) {
            recorder_pools.push_back(std::make_unique<CommandPool>(*master_semaphore, device));
        }
        for (size_t i = 0; i < NUM_RECORDERS; ++i) {
            recorders.emplace_back([this, i](std::stop_token token) { RecorderThread(token, i); });
        }
        LOG_INFO(Render_Vulkan, "Multi-core renderer: {} recording threads", NUM_RECORDERS);
        return;
    }
    AllocateWorkerCommandBuffer();
    worker_thread = std::jthread([this](std::stop_token token) { WorkerThread(token); });
}

Scheduler::~Scheduler() {
    if (!recorders.empty()) {
        // A submission waits for older segments, so none may stop before all of them are done.
        segments.WaitIdle();
    }
    RL::XRay::SetHasWorker(false);
}

u64 Scheduler::Flush(VkSemaphore signal_semaphore, VkSemaphore wait_semaphore) {
    // When flushing, we only send data to the worker thread; no waiting is necessary.
    const u64 signal_value = SubmitExecution(signal_semaphore, wait_semaphore);
    AllocateNewContext();
    return signal_value;
}

void Scheduler::Finish(VkSemaphore signal_semaphore, VkSemaphore wait_semaphore) {
    // When finishing, we need to wait for the submission to have executed on the device.
    const u64 presubmit_tick = CurrentTick();
    SubmitExecution(signal_semaphore, wait_semaphore);
    Wait(presubmit_tick);
    AllocateNewContext();
}

void Scheduler::WaitWorker() {
    DispatchWork();

    const RL::XRay::RenderWait xray;

    if (!recorders.empty()) {
        segments.WaitIdle();
        return;
    }

    // Ensure the queue is drained.
    {
        std::unique_lock ql{queue_mutex};
        event_cv.wait(ql, [this] { return work_queue.empty(); });
    }

    // Now wait for execution to finish.
    std::scoped_lock el{execution_mutex};
}

void Scheduler::DispatchWork() {
    if (chunk && !chunk->Empty()) {
        PushChunk(false);
    }
}

void Scheduler::PushChunk(bool closes_segment) {
    if (!recorders.empty()) {
        segments.Push(std::move(chunk), closes_segment);
    } else {
        {
            std::scoped_lock ql{queue_mutex};
            work_queue.push(std::move(chunk));
        }
        event_cv.notify_all();
    }
    AcquireNewChunk();
}

void Scheduler::SplitIfBehind(u32 new_draws) {
    if (recorders.empty()) {
        return;
    }
    segment_draws += new_draws;
    const u32 minimum = state.renderpass ? SPLIT_DRAWS_INSIDE_PASS : SPLIT_DRAWS_OUTSIDE_PASS;
    if (segment_draws < minimum || segments.Backlog() < SPLIT_BACKLOG) {
        return;
    }
    // The same steps as a submission, except that the query counters keep their values.
    EndRenderPass();
    // Conditional rendering can also be active outside of a render pass.
    query_cache->NotifySegment(false);
    InvalidateState();
    PushChunk(true);
    segment_draws = 0;
}

void Scheduler::BeginRenderPassImpl(const Framebuffer* framebuffer, VkRenderPass renderpass,
                                    const VkClearValue* clear_values, u32 clear_value_count) {
    const VkFramebuffer framebuffer_handle = framebuffer->Handle();
    const VkExtent2D render_area = framebuffer->RenderArea();
    state.renderpass = renderpass;
    state.framebuffer = framebuffer_handle;
    state.render_area = render_area;

    if (GPU::Logging::IsActive() && Settings::values.gpu_log_vulkan_calls.GetValue()) {
        const std::string render_pass_info =
            fmt::format("renderArea={}x{}, numImages={}", render_area.width, render_area.height,
                        framebuffer->NumImages());
        GPU::Logging::GPULogger::GetInstance().LogRenderPassBegin(render_pass_info);
    }

    std::array<VkClearValue, 9> values{};
    for (u32 i = 0; i < clear_value_count && i < values.size(); ++i) {
        values[i] = clear_values[i];
    }
    Record([renderpass, framebuffer_handle, render_area, values, clear_value_count](
               vk::CommandBuffer cmdbuf) {
        const VkRenderPassBeginInfo renderpass_bi{
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .pNext = nullptr,
            .renderPass = renderpass,
            .framebuffer = framebuffer_handle,
            .renderArea =
                {
                    .offset = {.x = 0, .y = 0},
                    .extent = render_area,
                },
            .clearValueCount = clear_value_count,
            .pClearValues = clear_value_count != 0 ? values.data() : nullptr,
        };
        cmdbuf.BeginRenderPass(renderpass_bi, VK_SUBPASS_CONTENTS_INLINE);
    });
    num_renderpass_images = framebuffer->NumImages();
    renderpass_images = framebuffer->Images();
    renderpass_image_ranges = framebuffer->ImageRanges();
    framebuffer->MarkResolveShadowsUpToDate();
}

void Scheduler::RealizeDeferredClear() {
    if (deferred_clear.framebuffer == nullptr) {
        return;
    }
    const DeferredClear dc = deferred_clear;
    deferred_clear = {};

    std::array<VkClearValue, 9> clear_values{};
    u32 count = 0;
    const RenderPassKey& base = dc.framebuffer->RenderPassKeyBase();
    for (u32 slot = 0; slot < 8; ++slot) {
        if (base.color_formats[slot] == VideoCore::Surface::PixelFormat::Invalid) {
            continue;
        }
        clear_values[count++] = dc.color_values[slot];
    }
    if (base.depth_format != VideoCore::Surface::PixelFormat::Invalid) {
        clear_values[count++] = dc.depth_stencil_value;
    }
    const u32 color_discard_mask =
        dc.framebuffer->DiscardsMsaaColor() ? dc.color_clear_mask : 0u;
    const bool depth_stencil_discard =
        dc.depth_stencil && dc.framebuffer->DiscardsMsaaDepthStencil();
    const VkRenderPass renderpass = dc.framebuffer->RenderPassVariant(
        dc.color_clear_mask, dc.depth_stencil, color_discard_mask, depth_stencil_discard);
    EndRenderPass();
    BeginRenderPassImpl(dc.framebuffer, renderpass, clear_values.data(), count);
}

bool Scheduler::DeferColorClear(const Framebuffer* framebuffer, u32 rt_slot,
                                const VkClearValue& value) {
    if (IsRenderPassActive()) {
        return false;
    }
    if (deferred_clear.framebuffer != nullptr && deferred_clear.framebuffer != framebuffer) {
        RealizeDeferredClear();
        EndRenderPass();
    }
    deferred_clear.framebuffer = framebuffer;
    deferred_clear.color_clear_mask |= 1u << rt_slot;
    deferred_clear.color_values[rt_slot] = value;
    return true;
}

bool Scheduler::DeferDepthStencilClear(const Framebuffer* framebuffer, const VkClearValue& value) {
    if (IsRenderPassActive()) {
        return false;
    }
    if (deferred_clear.framebuffer != nullptr && deferred_clear.framebuffer != framebuffer) {
        RealizeDeferredClear();
        EndRenderPass();
    }
    deferred_clear.framebuffer = framebuffer;
    deferred_clear.depth_stencil = true;
    deferred_clear.depth_stencil_value = value;
    return true;
}

void Scheduler::FlushDeferredClear() {
    if (deferred_clear.framebuffer == nullptr) {
        return;
    }
    RealizeDeferredClear();
    EndRenderPass();
}

void Scheduler::RequestRenderpass(const Framebuffer* framebuffer) {
    if (deferred_clear.framebuffer == framebuffer) {
        RealizeDeferredClear();
        return;
    }
    const VkRenderPass renderpass = framebuffer->RenderPass();
    const VkFramebuffer framebuffer_handle = framebuffer->Handle();
    const VkExtent2D render_area = framebuffer->RenderArea();
    if (renderpass == state.renderpass && framebuffer_handle == state.framebuffer &&
        render_area.width == state.render_area.width &&
        render_area.height == state.render_area.height) {
        return;
    }
    // Ends any active pass and realizes a deferred clear
    EndRenderPass();
    BeginRenderPassImpl(framebuffer, renderpass, nullptr, 0);
}

void Scheduler::RequestOutsideRenderPassOperationContext() {
    EndRenderPass();
}

bool Scheduler::UpdateGraphicsPipeline(GraphicsPipeline* pipeline) {
    if (state.graphics_pipeline == pipeline) {
        if (pipeline && pipeline->UsesExtendedDynamicState() &&
            state.needs_state_enable_refresh) {
            state_tracker.InvalidateStateEnableFlag();
            state.needs_state_enable_refresh = false;
        }
        return false;
    }

    state.graphics_pipeline = pipeline;

    if (!pipeline) {
        return true;
    }

    if (!pipeline->UsesExtendedDynamicState()) {
        state.needs_state_enable_refresh = true;
    } else if (state.needs_state_enable_refresh) {
        state_tracker.InvalidateStateEnableFlag();
        state.needs_state_enable_refresh = false;
    }

    return true;
}

bool Scheduler::UpdateRescaling(bool is_rescaling) {
    if (state.rescaling_defined && is_rescaling == state.is_rescaling) {
        return false;
    }
    state.rescaling_defined = true;
    state.is_rescaling = is_rescaling;
    return true;
}

bool Scheduler::UpdateDescriptorBufferChunk(u32 descriptor_chunk) {
    if (state.descriptor_buffer_bound && descriptor_chunk == state.descriptor_buffer_chunk) {
        return false;
    }
    state.descriptor_buffer_bound = true;
    state.descriptor_buffer_chunk = descriptor_chunk;
    return true;
}

void Scheduler::WorkerThread(std::stop_token stop_token) {
    Common::SetCurrentThreadName("VulkanWorker");
    Common::SetCurrentThreadPriority(Common::ThreadPriority::Critical);
    Common::SetCurrentThreadToPerformanceCores();

    const auto TryPopQueue{[this](auto& work) -> bool {
        if (work_queue.empty()) {
            return false;
        }

        work = std::move(work_queue.front());
        work_queue.pop();
        event_cv.notify_all();
        return true;
    }};

    while (!stop_token.stop_requested()) {
        std::unique_ptr<CommandChunk> work;

        {
            std::unique_lock lk{queue_mutex};

            // Wait for work.
            {
                const RL::XRay::Scope xray{RL::XRay::Part::WorkerIdle};
                event_cv.wait(lk, stop_token, [&] { return TryPopQueue(work); });
            }

            // If we've been asked to stop, we're done.
            if (stop_token.stop_requested()) {
                return;
            }

            // Exchange lock ownership so that we take the execution lock before
            // the queue lock goes out of scope. This allows us to force execution
            // to complete in the next step.
            void(std::exchange(lk, std::unique_lock{execution_mutex}));

            // Perform the work, tracking whether the chunk was a submission
            // before executing.
            const bool has_submit = work->HasSubmit();
            work->ExecuteAll(current_cmdbuf, current_upload_cmdbuf);

            // If the chunk was a submission, reallocate the command buffer.
            if (has_submit) {
                AllocateWorkerCommandBuffer();
            }
        }

        {
            std::scoped_lock rl{reserve_mutex};

            // Recycle the chunk back to the reserve.
            chunk_reserve.emplace_back(std::move(work));
        }
    }
}

void Scheduler::RecorderThread(std::stop_token stop_token, size_t index) {
    Common::SetCurrentThreadName("VulkanRecorder");
    Common::SetCurrentThreadPriority(Common::ThreadPriority::High);

    while (const auto segment = segments.Claim<RecorderIdle>(stop_token)) {
        Recording recording{segment->id, false};
        current_recording = &recording;
        auto [cmdbuf, upload_cmdbuf] = BeginCommandBuffers(*recorder_pools[index]);
        while (auto work = segments.Next<RecorderIdle>(*segment, stop_token)) {
            work->ExecuteAll(cmdbuf, upload_cmdbuf);
            {
                std::scoped_lock rl{reserve_mutex};
                chunk_reserve.emplace_back(std::move(work));
            }
            segments.ChunkDone();
        }
        if (stop_token.stop_requested()) {
            return;
        }
        if (!recording.submitted) {
            // A later segment submits these.
            upload_cmdbuf.End();
            cmdbuf.End();
            std::scoped_lock lock{recorded_mutex};
            recorded.emplace(segment->id, std::pair{*cmdbuf, *upload_cmdbuf});
        }
        current_recording = nullptr;
        segments.Finish(*segment);
    }
}

void Scheduler::WaitForEarlierSegments() {
    if (current_recording) {
        segments.WaitForEarlier(current_recording->segment);
    }
}

std::pair<vk::CommandBuffer, vk::CommandBuffer> Scheduler::BeginCommandBuffers(CommandPool& pool) {
    const auto begin = [&] {
        vk::CommandBuffer cmdbuf(pool.Commit(), device.GetDispatchLoader());
        cmdbuf.Begin({
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pNext = nullptr,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
            .pInheritanceInfo = nullptr,
        });
        return cmdbuf;
    };
    const vk::CommandBuffer cmdbuf = begin();
    return {cmdbuf, begin()};
}

void Scheduler::AllocateWorkerCommandBuffer() {
    std::tie(current_cmdbuf, current_upload_cmdbuf) = BeginCommandBuffers(*command_pool);
    gpu_timer.Begin(current_upload_cmdbuf);
}

std::vector<VkCommandBuffer> Scheduler::EndSubmission(vk::CommandBuffer cmdbuf,
                                                      vk::CommandBuffer upload_cmdbuf, u64 tick) {
    std::vector<VkCommandBuffer> uploads;
    std::vector<VkCommandBuffer> mains;
    if (current_recording) {
        WaitForEarlierSegments();
        current_recording->submitted = true;
        {
            // Older submissions already took theirs, so everything older belongs to this one.
            std::scoped_lock lock{recorded_mutex};
            const auto end = recorded.lower_bound(current_recording->segment);
            for (auto it = recorded.begin(); it != end; ++it) {
                mains.push_back(it->second.first);
                uploads.push_back(it->second.second);
            }
            recorded.erase(recorded.begin(), end);
        }
        if (RL::XRay::Enabled()) {
            // The first command buffer may be ended already, so the start time gets its own.
            vk::CommandBuffer timer_cmdbuf(submit_pool->Commit(), device.GetDispatchLoader());
            timer_cmdbuf.Begin({
                .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                .pNext = nullptr,
                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
                .pInheritanceInfo = nullptr,
            });
            gpu_timer.Begin(timer_cmdbuf);
            timer_cmdbuf.End();
            uploads.insert(uploads.begin(), *timer_cmdbuf);
        }
    }
    gpu_timer.End(cmdbuf, tick);
    gpu_timer.Collect([this](u64 value) { return master_semaphore->IsFree(value); });
    upload_cmdbuf.End();
    cmdbuf.End();
    // All uploads run before all other commands, no matter which segment they came from.
    uploads.push_back(*upload_cmdbuf);
    uploads.insert(uploads.end(), mains.begin(), mains.end());
    uploads.push_back(*cmdbuf);
    return uploads;
}

u64 Scheduler::SubmitExecution(VkSemaphore signal_semaphore, VkSemaphore wait_semaphore) {
    EndPendingOperations();
    InvalidateState();

    const u64 signal_value = master_semaphore->NextTick();
    RecordWithUploadBuffer([signal_semaphore, wait_semaphore, signal_value,
                            this](vk::CommandBuffer cmdbuf, vk::CommandBuffer upload_cmdbuf) {
        static constexpr VkMemoryBarrier WRITE_BARRIER{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        };
        upload_cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                                      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, WRITE_BARRIER);
        const auto cmdbuffers = EndSubmission(cmdbuf, upload_cmdbuf, signal_value);

        if (on_submit) {
            on_submit();
        }

        std::unique_lock lock{submit_mutex, std::defer_lock};
        {
            // The present thread can hold this while it waits for VSync.
            const RL::XRay::Scope xray{RL::XRay::Part::WorkerIdle};
            lock.lock();
        }
        switch (const VkResult result = master_semaphore->SubmitQueue(
                    cmdbuffers, signal_semaphore, wait_semaphore, signal_value)) {
        case VK_SUCCESS:
            // Log successful queue submission
            if (GPU::Logging::IsActive() &&
                Settings::values.gpu_log_vulkan_calls.GetValue()) {
                GPU::Logging::GPULogger::GetInstance().LogVulkanCall(
                    "vkQueueSubmit", "", VK_SUCCESS);
            }
            break;
        case VK_ERROR_DEVICE_LOST:
            device.ReportLoss();
            [[fallthrough]];
        default:
            vk::Check(result);
            break;
        }
    });
    chunk->MarkSubmit();
    PushChunk(true);
    segment_draws = 0;
    return signal_value;
}

void Scheduler::AllocateNewContext() {
    // Enable counters once again. These are disabled when a command buffer is finished.
}

void Scheduler::InvalidateState() {
    state.graphics_pipeline = nullptr;
    state.rescaling_defined = false;
    state.descriptor_buffer_bound = false;
    state.compute_read_barrier_clean = false;
    state_tracker.InvalidateCommandBufferState();
}

void Scheduler::EndPendingOperations() {
    if (query_cache) {
        query_cache->CounterReset(VideoCommon::QueryType::ZPassPixelCount64);
    }
    EndRenderPass();
}

void Scheduler::EndRenderPass()
    {
        RealizeDeferredClear();
        if (!state.renderpass) {
            return;
        }

        query_cache->CounterClose(VideoCommon::QueryType::StreamingByteCount);

        // Log render pass end
        if (GPU::Logging::IsActive() &&
            Settings::values.gpu_log_vulkan_calls.GetValue()) {
            GPU::Logging::GPULogger::GetInstance().LogRenderPassEnd();
        }

        query_cache->CounterEnable(VideoCommon::QueryType::ZPassPixelCount64, false);
        query_cache->NotifySegment(false);

        const bool has_shader_writes = state.renderpass_shader_writes;
        state.renderpass_shader_writes = false;

        Record([num_images = num_renderpass_images,
                       images = renderpass_images,
                       ranges = renderpass_image_ranges,
                       has_transform_feedback = device.IsExtTransformFeedbackSupported(),
                       has_shader_writes](vk::CommandBuffer cmdbuf) {
            std::array<VkImageMemoryBarrier, 9> barriers;
            for (size_t i = 0; i < num_images; ++i) {
                const VkImageSubresourceRange& range = ranges[i];
                const bool is_color = (range.aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) != 0;
                const bool is_depth_stencil = (range.aspectMask
                                              & (VK_IMAGE_ASPECT_DEPTH_BIT
                                                 | VK_IMAGE_ASPECT_STENCIL_BIT)) !=0;

                VkAccessFlags src_access = 0;

                if (is_color)
                    src_access |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                else if (is_depth_stencil)
                    src_access |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
                else
                    src_access |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                  | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

                barriers[i] = VkImageMemoryBarrier{
                        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                        .pNext = nullptr,
                        .srcAccessMask = src_access,
                        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
                                         | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                                         | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT
                                         | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT
                                         | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                        .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
                        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                        .image = images[i],
                        .subresourceRange = range,
                };
            }
            cmdbuf.EndRenderPass();
            if (has_shader_writes) {
                // Only stall GPU consumer stages and flush shader writes when a draw in this pass
                // actually wrote storage buffers or images.
                static constexpr VkPipelineStageFlags SHADER_WRITE_DST_STAGES =
                    VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT |
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
                static constexpr VkMemoryBarrier SHADER_WRITE_BARRIER{
                    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                    .pNext = nullptr,
                    .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                    .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                                     VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT |
                                     VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                     VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                };
                cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT, SHADER_WRITE_DST_STAGES, 0,
                                       SHADER_WRITE_BARRIER, nullptr,
                                       vk::Span(barriers.data(), num_images));
            } else {
                cmdbuf.PipelineBarrier(
                    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                    vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER, 0, nullptr, nullptr,
                    vk::Span(barriers.data(), num_images));
            }
            if (has_transform_feedback) {
                static constexpr VkMemoryBarrier XFB_OUTPUT_BARRIER{
                    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                    .pNext = nullptr,
                    .srcAccessMask = VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
                    .dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                };
                cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT,
                                       VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                       0, XFB_OUTPUT_BARRIER);
            }
        });

        state.renderpass = VkRenderPass{};
        num_renderpass_images = 0;
    }


void Scheduler::AcquireNewChunk() {
    std::scoped_lock rl{reserve_mutex};

    if (chunk_reserve.empty()) {
        // If we don't have anything reserved, we need to make a new chunk.
        chunk = std::make_unique<CommandChunk>();
    } else {
        // Otherwise, we can just take from the reserve.
        chunk = std::move(chunk_reserve.back());
        chunk_reserve.pop_back();
    }
}

} // namespace Vulkan
