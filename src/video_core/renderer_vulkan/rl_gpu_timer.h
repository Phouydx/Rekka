// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>

#include "common/common_types.h"
#include "common/rl_xray.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

/// Measures how long the graphics card works on our submissions, for RL-Monitor.
/// Only the scheduler's worker thread may use it.
class RLGpuTimer {
    static constexpr u32 NUM_SLOTS = 512;

public:
    explicit RLGpuTimer(const Device& device_) : device{device_} {}

    /// Marks the start of a submission in its first command buffer.
    void Begin(vk::CommandBuffer cmdbuf) {
        recording = RL::XRay::Enabled() && write - read < NUM_SLOTS &&
                    device.GetTimestampPeriod() > 0.0f;
        if (!recording) {
            return;
        }
        const auto& dev = device.GetLogical();
        if (!pool) {
            mask = device.GetTimestampMask();
            pool = dev.CreateQueryPool({
                .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .queryType = VK_QUERY_TYPE_TIMESTAMP,
                .queryCount = NUM_SLOTS * 2,
                .pipelineStatistics = 0,
            });
        }
        const u32 query = static_cast<u32>(write % NUM_SLOTS) * 2;
        dev.ResetQueryPool(*pool, query, 2);
        cmdbuf.WriteTimestamp(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, *pool, query);
    }

    /// Marks the end of a submission in its last command buffer.
    void End(vk::CommandBuffer cmdbuf, u64 tick) {
        if (!recording) {
            return;
        }
        recording = false;
        const u32 slot = static_cast<u32>(write % NUM_SLOTS);
        cmdbuf.WriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, *pool, slot * 2 + 1);
        ticks[slot] = tick;
        ++write;
    }

    /// Reads the submissions the graphics card has finished, without waiting.
    template <typename IsFree>
    void Collect(IsFree&& is_free) {
        for (; read < write; ++read) {
            const u32 slot = static_cast<u32>(read % NUM_SLOTS);
            if (!is_free(ticks[slot])) {
                return;
            }
            std::array<u64, 2> times{};
            if (device.GetLogical().GetQueryResults(*pool, slot * 2, 2, sizeof(times),
                                                    times.data(), sizeof(u64),
                                                    VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
                continue;
            }
            // Submissions can overlap on the graphics card. Count shared time once.
            const u64 busy = RL::XRay::NewBusyTicks(times[0], times[1], last_end, mask);
            RL::XRay::AddGpuBusy(
                static_cast<s64>(static_cast<f64>(busy) * device.GetTimestampPeriod()));
            last_end = times[1];
        }
    }

private:
    const Device& device;
    vk::QueryPool pool;
    std::array<u64, NUM_SLOTS> ticks{};
    u64 write{}, read{}, last_end{}, mask{};
    bool recording{};
};

} // namespace Vulkan
