// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <vector>

#ifdef __ANDROID__
#include <android/api-level.h>
#endif

#include "common/logging.h"
#include "common/redline.h"
#include "common/rl_xray.h"
#include "common/settings.h"
#include "common/settings_enums.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/vulkan_common/vk_enum_string_helper.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"
#include "vulkan/vulkan_core.h"

namespace Vulkan {

namespace {

VkSurfaceFormatKHR ChooseSwapSurfaceFormat(vk::Span<VkSurfaceFormatKHR> formats) {
    if (formats.size() == 1 && formats[0].format == VK_FORMAT_UNDEFINED) {
        VkSurfaceFormatKHR format;
        format.format = VK_FORMAT_B8G8R8A8_UNORM;
        format.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        return format;
    }
    const auto& found = std::find_if(formats.begin(), formats.end(), [](const auto& format) {
        return format.format == VK_FORMAT_B8G8R8A8_UNORM &&
               format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    });
    return found != formats.end() ? *found : formats[0];
}

static VkPresentModeKHR ChooseSwapPresentMode(bool has_imm, bool has_mailbox,
                                              bool has_fifo_relaxed) {
    // Mailbox doesn't lock the application like FIFO (vsync)
    // FIFO present mode locks the framerate to the monitor's refresh rate
    Settings::VSyncMode setting = [has_imm, has_mailbox]() {
        // Choose Mailbox or Immediate if unlocked and those modes are supported
        const auto mode = Settings::values.vsync_mode.GetValue();
        if (Settings::values.frame_gen.GetValue()) {
            return mode == Settings::VSyncMode::FifoRelaxed ? mode : Settings::VSyncMode::Fifo;
        }
        if (Settings::values.use_speed_limit.GetValue() &&
            Settings::values.current_speed_mode.GetValue() != Settings::SpeedMode::Turbo) {
            return mode;
        }
        switch (mode) {
        case Settings::VSyncMode::Fifo:
        case Settings::VSyncMode::FifoRelaxed:
            if (has_mailbox) {
                return Settings::VSyncMode::Mailbox;
            } else if (has_imm) {
                return Settings::VSyncMode::Immediate;
            }
            [[fallthrough]];
        default:
            return mode;
        }
    }();
    if (Settings::LowLatencyActive() && (setting == Settings::VSyncMode::Fifo ||
                                         setting == Settings::VSyncMode::FifoRelaxed)) {
        // FIFO shows every queued image in turn, so each waiting image adds a whole refresh.
        if (has_mailbox) {
            setting = Settings::VSyncMode::Mailbox;
        } else if (has_imm) {
            setting = Settings::VSyncMode::Immediate;
        }
    }
    if (setting == Settings::VSyncMode::Immediate && !has_imm) {
        setting = Settings::VSyncMode::Mailbox;
    }
    if ((setting == Settings::VSyncMode::Mailbox && !has_mailbox) ||
        (setting == Settings::VSyncMode::FifoRelaxed && !has_fifo_relaxed)) {
        setting = Settings::VSyncMode::Fifo;
    }

    switch (setting) {
    case Settings::VSyncMode::Immediate:
        return VK_PRESENT_MODE_IMMEDIATE_KHR;
    case Settings::VSyncMode::Mailbox:
        return VK_PRESENT_MODE_MAILBOX_KHR;
    case Settings::VSyncMode::Fifo:
        return VK_PRESENT_MODE_FIFO_KHR;
    case Settings::VSyncMode::FifoRelaxed:
        return VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    default:
        return VK_PRESENT_MODE_FIFO_KHR;
    }
}

VkExtent2D ChooseSwapExtent(const VkSurfaceCapabilitiesKHR& capabilities, u32 width, u32 height) {
    constexpr auto undefined_size{(std::numeric_limits<u32>::max)()};
    if (capabilities.currentExtent.width != undefined_size) {
        return capabilities.currentExtent;
    }
    VkExtent2D extent;
    extent.width = (std::max)(capabilities.minImageExtent.width,
                            (std::min)(capabilities.maxImageExtent.width, width));
    extent.height = (std::max)(capabilities.minImageExtent.height,
                             (std::min)(capabilities.maxImageExtent.height, height));
    return extent;
}

bool IsDriverPacingResponse() {
    const auto response = Settings::ActiveResponse();
    return response == Settings::RLResponse::LowLatency || response == Settings::RLResponse::Boost;
}

bool IsRetriableDriverPacingCreationError(VkResult result) {
    return result == VK_ERROR_EXTENSION_NOT_PRESENT || result == VK_ERROR_FEATURE_NOT_PRESENT ||
           result == VK_ERROR_INITIALIZATION_FAILED;
}

VkCompositeAlphaFlagBitsKHR ChooseAlphaFlags(const VkSurfaceCapabilitiesKHR& capabilities) {
    if (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
        return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    } else if (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) {
        return VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    } else {
        LOG_ERROR(Render_Vulkan, "Unknown composite alpha flags value {:#x}",
                  capabilities.supportedCompositeAlpha);
        return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    }
}

} // Anonymous namespace

Swapchain::Swapchain(
    VkSurfaceKHR_T* surface_,
    const Device& device_,
    Scheduler& scheduler_,
    u32 width_,
    u32 height_)
    : surface(surface_)
    , device{device_}
    , scheduler{scheduler_}
{
    Create(surface, width_, height_);
}

Swapchain::~Swapchain() = default;

bool Swapchain::LoadDriverPacingFunctions() {
    const auto& dld = device.GetDispatchLoader();
    const VkDevice logical = *device.GetLogical();
    vkSetLatencySleepModeNV = reinterpret_cast<PFN_vkSetLatencySleepModeNV>(
        dld.vkGetDeviceProcAddr(logical, "vkSetLatencySleepModeNV"));
    vkLatencySleepNV = reinterpret_cast<PFN_vkLatencySleepNV>(
        dld.vkGetDeviceProcAddr(logical, "vkLatencySleepNV"));
    vkSetLatencyMarkerNV = reinterpret_cast<PFN_vkSetLatencyMarkerNV>(
        dld.vkGetDeviceProcAddr(logical, "vkSetLatencyMarkerNV"));
    const auto get_timings = reinterpret_cast<PFN_vkGetLatencyTimingsNV>(
        dld.vkGetDeviceProcAddr(logical, "vkGetLatencyTimingsNV"));
    const auto notify_out_of_band = reinterpret_cast<PFN_vkQueueNotifyOutOfBandNV>(
        dld.vkGetDeviceProcAddr(logical, "vkQueueNotifyOutOfBandNV"));
    return vkSetLatencySleepModeNV && vkLatencySleepNV && vkSetLatencyMarkerNV && get_timings &&
           notify_out_of_band;
}

void Swapchain::CreateDriverPacingSemaphore() {
    if (latency_semaphore) {
        return;
    }
    const VkSemaphoreTypeCreateInfo semaphore_type{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .pNext = nullptr,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
        .initialValue = 0,
    };
    const VkSemaphoreCreateInfo semaphore_ci{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &semaphore_type,
        .flags = 0,
    };
    latency_semaphore = device.GetLogical().CreateSemaphore(semaphore_ci);
}

void Swapchain::ConfigureDriverPacing() {
    try {
        CreateDriverPacingSemaphore();
    } catch (const vk::Exception& error) {
        if (error.GetResult() == VK_ERROR_DEVICE_LOST) {
            device.ReportLoss();
            throw;
        }
        if (!latency_fallback_logged.exchange(true)) {
            LOG_WARNING(Render_Vulkan,
                        "Driver pacing unavailable during semaphore initialization: {}; using existing presentation",
                        error.what());
        }
        DisableDriverPacingLocked();
        return;
    }

    const auto response = Settings::ActiveResponse();
    const VkLatencySleepModeInfoNV sleep_mode{
        .sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_MODE_INFO_NV,
        .pNext = nullptr,
        .lowLatencyMode = VK_TRUE,
        .lowLatencyBoost = response == Settings::RLResponse::Boost ? VK_TRUE : VK_FALSE,
        .minimumIntervalUs = 0,
    };
    const VkResult result =
        vkSetLatencySleepModeNV(*device.GetLogical(), *swapchain, &sleep_mode);
    if (result == VK_ERROR_DEVICE_LOST) {
        device.ReportLoss();
        vk::Check(result);
    }
    if (result != VK_SUCCESS) {
        if (!latency_fallback_logged.exchange(true)) {
            LOG_WARNING(Render_Vulkan,
                        "Driver pacing initialization failed with {}; using existing presentation",
                        string_VkResult(result));
        }
        DisableDriverPacingLocked();
        return;
    }

    latency_state.Activate();
    if (!latency_state.DriverPacing()) {
        DisableDriverPacingLocked();
        return;
    }
    driver_pacing.store(true);
    if (!latency_activation_logged.exchange(true)) {
        LOG_INFO(Render_Vulkan, "Driver pacing activated in {} mode",
                 response == Settings::RLResponse::Boost ? "boost" : "low latency");
    }
}

void Swapchain::DisableDriverPacing() {
    std::unique_lock latency_lock{latency_swapchain_mutex};
    DisableDriverPacingLocked();
}

void Swapchain::DisableDriverPacingLocked() {
    driver_pacing.store(false);
    latency_state.Deactivate();
    if (swapchain && latency_swapchain_enabled && vkSetLatencySleepModeNV) {
        const VkLatencySleepModeInfoNV sleep_mode{
            .sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_MODE_INFO_NV,
            .pNext = nullptr,
            .lowLatencyMode = VK_FALSE,
            .lowLatencyBoost = VK_FALSE,
            .minimumIntervalUs = 0,
        };
        const VkResult result =
            vkSetLatencySleepModeNV(*device.GetLogical(), *swapchain, &sleep_mode);
        if (result != VK_SUCCESS) {
            LOG_DEBUG(Render_Vulkan, "Failed to disable driver pacing cleanly: {}",
                      string_VkResult(result));
        }
    }
    latency_swapchain_enabled = false;
}

u64 Swapchain::BeginLowLatencyFrame() {
    if (!driver_pacing.load() || !latency_state.DriverPacing()) {
        return 0;
    }

    bool skipped_for_recreation = false;
    std::uint64_t frame_id = 0;
    try {
        frame_id = latency_state.BeginFrame(
            [this, &skipped_for_recreation](std::uint64_t value) {
                std::unique_lock latency_lock{latency_swapchain_mutex};
                if (!driver_pacing.load() || !swapchain || !vkLatencySleepNV) {
                    skipped_for_recreation = true;
                    return true;
                }
                const VkLatencySleepInfoNV sleep_info{
                    .sType = VK_STRUCTURE_TYPE_LATENCY_SLEEP_INFO_NV,
                    .pNext = nullptr,
                    .signalSemaphore = *latency_semaphore,
                    .value = value,
                };
                const VkResult result =
                    vkLatencySleepNV(*device.GetLogical(), *swapchain, &sleep_info);
                if (result != VK_SUCCESS) {
                    throw vk::Exception(result);
                }
                return true;
            },
            [this, &skipped_for_recreation](std::uint64_t value) {
                if (skipped_for_recreation) {
                    return true;
                }
                return latency_semaphore.Wait(value, 50'000'000);
            });
    } catch (const vk::Exception& error) {
        if (!latency_error_logged.exchange(true)) {
            LOG_WARNING(Render_Vulkan,
                        "Driver pacing disabled after latency sleep error {}; using existing presentation",
                        string_VkResult(error.GetResult()));
        }
        DisableDriverPacing();
        if (error.GetResult() == VK_ERROR_DEVICE_LOST) {
            device.ReportLoss();
            throw;
        }
        return 0;
    }

    if (skipped_for_recreation) {
        return 0;
    }
    if (frame_id == 0) {
        if (latency_state.Failed()) {
            if (!latency_error_logged.exchange(true)) {
                LOG_WARNING(Render_Vulkan,
                            "Driver pacing disabled after repeated latency wait timeouts; using existing presentation");
            }
            DisableDriverPacing();
        } else {
            LOG_DEBUG(Render_Vulkan,
                      "Latency wait timed out for one frame; skipping low-latency markers for this frame");
        }
        return 0;
    }
    Mark(VK_LATENCY_MARKER_SIMULATION_START_NV, frame_id);
    Mark(VK_LATENCY_MARKER_SIMULATION_END_NV, frame_id);
    Mark(VK_LATENCY_MARKER_RENDERSUBMIT_START_NV, frame_id);
    return frame_id;
}

void Swapchain::Mark(VkLatencyMarkerNV marker, u64 frame_id) {
    std::shared_lock latency_lock{latency_swapchain_mutex};
    if (!driver_pacing.load() || !swapchain || !vkSetLatencyMarkerNV) {
        return;
    }
    if (!latency_state.CanMark(frame_id)) {
        return;
    }
    const VkSetLatencyMarkerInfoNV marker_info{
        .sType = VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV,
        .pNext = nullptr,
        .presentID = frame_id,
        .marker = marker,
    };
    vkSetLatencyMarkerNV(*device.GetLogical(), *swapchain, &marker_info);
}

bool Swapchain::Create(
    VkSurfaceKHR_T* surface_,
    u32 width_,
    u32 height_)
{
    is_outdated = false;
    is_suboptimal = false;
    width = width_;
    height = height_;
    surface = surface_;

    const auto physical_device = device.GetPhysical();
    const auto capabilities{physical_device.GetSurfaceCapabilitiesKHR(VkSurfaceKHR(surface))};
    if (capabilities.maxImageExtent.width == 0 || capabilities.maxImageExtent.height == 0) {
        is_outdated = true;
        if (image_count == 0) {
            // The game started without a visible window. Frames are made for the swapchain that will
            // follow, so tell what it will be like.
            ChooseFormats();
            image_count = 3;
        }
        return false;
    }

    Destroy();

    CreateSwapchain(capabilities);
    CreateSemaphores();

    resource_ticks.clear();
    resource_ticks.resize(image_count);
    return true;
}

bool Swapchain::AcquireNextImage(bool wait_and_pace, double display_refresh_hz) {
    const VkResult result = [&] {
        const RL::XRay::RenderWait xray;
        std::shared_lock latency_lock{latency_swapchain_mutex};
        return device.GetLogical().AcquireNextImageKHR(
            *swapchain, (std::numeric_limits<u64>::max)(), *present_semaphores[frame_index],
            VK_NULL_HANDLE, &image_index);
    }();
    switch (result) {
    case VK_SUCCESS:
        break;
    case VK_SUBOPTIMAL_KHR:
        is_suboptimal = true;
        break;
    case VK_ERROR_OUT_OF_DATE_KHR:
        is_outdated = true;
        break;
    case VK_ERROR_SURFACE_LOST_KHR:
        vk::Check(result);
        break;
    default:
        LOG_ERROR(Render_Vulkan, "vkAcquireNextImageKHR returned {}", string_VkResult(result));
        break;
    }

    if (!wait_and_pace) {
        return is_suboptimal || is_outdated;
    }

    const auto wait_with_frame_pacing = [this, display_refresh_hz] {
        if (Settings::LowLatencyActive() || DriverPacing()) {
            scheduler.Wait(resource_ticks[image_index]);
            return;
        }
        double target_fps = 0.0;
        switch (Settings::values.frame_pacing_mode.GetValue()) {
        case Settings::FramePacingMode::Target_Auto:
            break;
        case Settings::FramePacingMode::Target_30:
            target_fps = 30.0;
            break;
        case Settings::FramePacingMode::Target_60:
            target_fps = 60.0;
            break;
        case Settings::FramePacingMode::Target_90:
            target_fps = 90.0;
            break;
        case Settings::FramePacingMode::Target_120:
            target_fps = 120.0;
            break;
        }
        const bool fifo_mode = present_mode == VK_PRESENT_MODE_FIFO_KHR ||
                               present_mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        if (target_fps <= 0.0 ||
            (fifo_mode && display_refresh_hz > 0.0 && target_fps >= display_refresh_hz - 1.0)) {
            scheduler.Wait(resource_ticks[image_index]);
            return;
        }
        scheduler.Wait(resource_ticks[image_index], target_fps);
    };

#ifdef __ANDROID__
    if (android_get_device_api_level() >= 30) {
        scheduler.Wait(resource_ticks[image_index]);
    } else {
        wait_with_frame_pacing();
    }
#else
    wait_with_frame_pacing();
#endif

    resource_ticks[image_index] = scheduler.CurrentTick();

    return is_suboptimal || is_outdated;
}

void Swapchain::Present(VkSemaphore render_semaphore, u64 latency_frame_id) {
    const auto present_queue{device.GetPresentQueue()};
    const VkPresentInfoKHR present_info{
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .pNext = nullptr,
        .waitSemaphoreCount = render_semaphore ? 1U : 0U,
        .pWaitSemaphores = &render_semaphore,
        .swapchainCount = 1,
        .pSwapchains = swapchain.address(),
        .pImageIndices = &image_index,
        .pResults = nullptr,
    };
    const RL::XRay::RenderWait xray; // VSync can block here
    std::scoped_lock lock{scheduler.submit_mutex};
    Mark(VK_LATENCY_MARKER_PRESENT_START_NV, latency_frame_id);
    const VkResult result = [&] {
        std::shared_lock latency_lock{latency_swapchain_mutex};
        return present_queue.Present(present_info);
    }();
    Mark(VK_LATENCY_MARKER_PRESENT_END_NV, latency_frame_id);
    switch (result) {
    case VK_SUCCESS:
        break;
    case VK_SUBOPTIMAL_KHR:
        LOG_DEBUG(Render_Vulkan, "Suboptimal swapchain");
        break;
    case VK_ERROR_OUT_OF_DATE_KHR:
        is_outdated = true;
        break;
    case VK_ERROR_SURFACE_LOST_KHR:
        vk::Check(result);
        break;
    default:
        LOG_CRITICAL(Render_Vulkan, "Failed to present with error {}", string_VkResult(result));
        break;
    }
    ++frame_index;
    if (frame_index >= image_count) {
        frame_index = 0;
    }
}

void Swapchain::ChooseFormats() {
    surface_format = ChooseSwapSurfaceFormat(
        device.GetPhysical().GetSurfaceFormatsKHR(VkSurfaceKHR(surface)));
#ifdef ANDROID
    // Android is already ordered the same as Switch.
    image_view_format = VK_FORMAT_R8G8B8A8_UNORM;
#else
    image_view_format = VK_FORMAT_B8G8R8A8_UNORM;
#endif
}

void Swapchain::CreateSwapchain(const VkSurfaceCapabilitiesKHR& capabilities) {
    const auto physical_device{device.GetPhysical()};
    const auto present_modes = physical_device.GetSurfacePresentModesKHR(VkSurfaceKHR(surface));

    has_mailbox = std::find(present_modes.begin(), present_modes.end(), VK_PRESENT_MODE_MAILBOX_KHR)
                  != present_modes.end();
    has_imm = std::find(present_modes.begin(), present_modes.end(),
                        VK_PRESENT_MODE_IMMEDIATE_KHR) != present_modes.end();
    has_fifo_relaxed = std::find(present_modes.begin(), present_modes.end(),
                                 VK_PRESENT_MODE_FIFO_RELAXED_KHR) != present_modes.end();

    const VkCompositeAlphaFlagBitsKHR alpha_flags{ChooseAlphaFlags(capabilities)};
    ChooseFormats();
    present_mode = ChooseSwapPresentMode(has_imm, has_mailbox, has_fifo_relaxed);

    u32 requested_image_count{capabilities.minImageCount + 1};
    // Ensure Triple buffering if possible.
    if (capabilities.maxImageCount > 0) {
        if (requested_image_count > capabilities.maxImageCount) {
            requested_image_count = capabilities.maxImageCount;
        } else {
            requested_image_count =
                (std::max)(requested_image_count, (std::min)(3U, capabilities.maxImageCount));
        }
    } else {
        requested_image_count = (std::max)(requested_image_count, 3U);
    }
    VkSwapchainCreateInfoKHR swapchain_ci{
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .pNext = nullptr,
        .flags = 0,
        .surface = VkSurfaceKHR(surface),
        .minImageCount = requested_image_count,
        .imageFormat = surface_format.format,
        .imageColorSpace = surface_format.colorSpace,
        .imageExtent = {},
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
#ifdef __ANDROID__
        // On Android, do not allow surface rotation to deviate from the frontend.
        .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
#else
        .preTransform = capabilities.currentTransform,
#endif
        .compositeAlpha = alpha_flags,
        .presentMode = present_mode,
        .clipped = VK_FALSE,
        .oldSwapchain = VkSwapchainKHR{},
    };
    const u32 graphics_family{device.GetGraphicsFamily()};
    const u32 present_family{device.GetPresentFamily()};
    const std::array<u32, 2> queue_indices{graphics_family, present_family};
    if (graphics_family != present_family) {
        swapchain_ci.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        swapchain_ci.queueFamilyIndexCount = static_cast<u32>(queue_indices.size());
        swapchain_ci.pQueueFamilyIndices = queue_indices.data();
    }
    // According to Vulkan spec, when using VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR,
    // the base format (imageFormat) MUST be included in pViewFormats
    const std::array view_formats{
        swapchain_ci.imageFormat,  // Base format MUST be first
        VK_FORMAT_B8G8R8A8_UNORM,
        VK_FORMAT_B8G8R8A8_SRGB,
#ifdef __ANDROID__
        VK_FORMAT_R8G8B8A8_UNORM,  // Android may use RGBA
        VK_FORMAT_R8G8B8A8_SRGB,
#endif
    };
    VkImageFormatListCreateInfo format_list{
        .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO_KHR,
        .pNext = nullptr,
        .viewFormatCount = static_cast<u32>(view_formats.size()),
        .pViewFormats = view_formats.data(),
    };
    if (device.IsKhrSwapchainMutableFormatEnabled()) {
        format_list.pNext = std::exchange(swapchain_ci.pNext, &format_list);
        swapchain_ci.flags |= VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR;
    }

    VkSwapchainLatencyCreateInfoNV latency_create{
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV,
        .pNext = nullptr,
        .latencyModeEnable = VK_TRUE,
    };
    const bool wants_driver_pacing = !latency_state.Failed() && IsDriverPacingResponse() &&
                                     device.SupportsDriverPacing(VkSurfaceKHR(surface),
                                                                 present_mode) &&
                                     LoadDriverPacingFunctions();
    if (wants_driver_pacing) {
        latency_create.pNext = std::exchange(swapchain_ci.pNext, &latency_create);
    } else if (!latency_state.Failed() && IsDriverPacingResponse() &&
               !latency_fallback_logged.exchange(true)) {
        LOG_WARNING(Render_Vulkan,
                    "Driver pacing is unavailable for this surface or present mode; using existing presentation");
    }

    // Request the size again to reduce the possibility of a TOCTOU race condition.
    const auto updated_capabilities = physical_device.GetSurfaceCapabilitiesKHR(VkSurfaceKHR(surface));
    swapchain_ci.imageExtent = ChooseSwapExtent(updated_capabilities, width, height);
    // Don't add code within this and the swapchain creation.
    std::unique_lock latency_lock{latency_swapchain_mutex};
    bool created_with_driver_pacing = false;
    try {
        swapchain = device.GetLogical().CreateSwapchainKHR(swapchain_ci);
        created_with_driver_pacing = wants_driver_pacing;
    } catch (const vk::Exception& error) {
        if (!wants_driver_pacing ||
            !IsRetriableDriverPacingCreationError(error.GetResult())) {
            throw;
        }
        if (!latency_fallback_logged.exchange(true)) {
            LOG_WARNING(Render_Vulkan,
                        "Driver pacing swapchain creation failed with {}; retrying without it",
                        string_VkResult(error.GetResult()));
        }
        swapchain_ci.pNext = latency_create.pNext;
        swapchain = device.GetLogical().CreateSwapchainKHR(swapchain_ci);
    }

    latency_swapchain_enabled = created_with_driver_pacing;
    if (created_with_driver_pacing) {
        ConfigureDriverPacing();
    } else {
        driver_pacing.store(false);
        latency_state.Deactivate();
    }

    extent = swapchain_ci.imageExtent;

    images = swapchain.GetImages();
    image_count = static_cast<u32>(images.size());
}

void Swapchain::CreateSemaphores() {
    present_semaphores.resize(image_count);
    std::ranges::generate(present_semaphores,
                          [this] { return device.GetLogical().CreateSemaphore(); });
    render_semaphores.resize(image_count);
    std::ranges::generate(render_semaphores,
                          [this] { return device.GetLogical().CreateSemaphore(); });
}

void Swapchain::Destroy() {
    std::unique_lock latency_lock{latency_swapchain_mutex};
    frame_index = 0;
    latency_state.ResetForRecreation();
    DisableDriverPacingLocked();
    present_semaphores.clear();
    render_semaphores.clear();
    swapchain.reset();
}

bool Swapchain::NeedsPresentModeUpdate() const {
    const auto requested_mode = ChooseSwapPresentMode(has_imm, has_mailbox, has_fifo_relaxed);
    return present_mode != requested_mode;
}

} // namespace Vulkan
