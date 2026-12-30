// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Shows made-up frames in a real window through the present manager. Hidden, because it needs a
// display: run it with "tests [present]".

#ifdef _WIN32

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <thread>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "common/dynamic_library.h"
#include "common/rl_latency.h"
#include "common/rl_refresh_lock.h"
#include "common/settings.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/graphics_context.h"
#include "video_core/renderer_vulkan/present/rl_motion_scene.h"
#include "video_core/renderer_vulkan/present/util.h"
#include "video_core/renderer_vulkan/frame_counter.h"
#include "video_core/renderer_vulkan/rl_frame_timer.h"
#include "video_core/renderer_vulkan/vk_present_manager.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_state_tracker.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_instance.h"
#include "video_core/vulkan_common/vulkan_library.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_surface.h"

#include <windows.h>

using namespace Vulkan;
using Clock = std::chrono::steady_clock;

namespace {

/// A window that never takes the focus, with a thread that keeps it responsive.
class TestWindow final : public Core::Frontend::EmuWindow {
public:
    TestWindow(u32 width, u32 height, bool minimized) {
        std::atomic<HWND> created{};
        thread = std::jthread([&created, width, height, minimized](std::stop_token token) {
            const HWND window = CreateWindowExW(
                WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"RL-Motion test", WS_POPUP, 40, 40,
                static_cast<int>(width), static_cast<int>(height), nullptr, nullptr, nullptr,
                nullptr);
            ShowWindow(window, minimized ? SW_SHOWMINNOACTIVE : SW_SHOWNOACTIVATE);
            created = window;
            created.notify_all();
            while (!token.stop_requested()) {
                MSG message;
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    DispatchMessageW(&message);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
            }
            DestroyWindow(window);
        });
        created.wait(nullptr);
        window_info.type = Core::Frontend::WindowSystemType::Windows;
        window_info.render_surface = created.load();
    }

    void Resize(u32 width, u32 height) {
        SetWindowPos(static_cast<HWND>(window_info.render_surface), nullptr, 0, 0,
                     static_cast<int>(width), static_cast<int>(height),
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void Minimize(bool minimized) {
        const HWND window = static_cast<HWND>(window_info.render_surface);
        ShowWindow(window, minimized ? SW_SHOWMINNOACTIVE : SW_SHOWNOACTIVATE);
        CHECK((IsIconic(window) != FALSE) == minimized);
    }

    std::unique_ptr<Core::Frontend::GraphicsContext> CreateSharedContext() const override {
        return nullptr;
    }
    bool IsShown() const override {
        return true;
    }

private:
    std::jthread thread;
};

struct Presenter {
    explicit Presenter(u32 width, u32 height, bool minimized = false)
        : window{width, height, minimized}, library{OpenLibrary()},
          instance{CreateInstance(*library, dld, VK_API_VERSION_1_1,
                                  Core::Frontend::WindowSystemType::Windows, false)},
          surface{CreateSurface(instance, window.GetWindowInfo())},
          device{*instance, vk::PhysicalDevice(instance.EnumeratePhysicalDevices().at(0), dld),
                 *surface, dld},
          allocator{device}, scheduler{device, state_tracker},
          swapchain{*surface, device, scheduler, width, height} {
        present.emplace(instance, window, device, allocator, scheduler, swapchain, surface);

        const VkAttachmentDescription attachment{
            .flags = 0,
            .format = swapchain.GetImageViewFormat(),
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .finalLayout = VK_IMAGE_LAYOUT_GENERAL,
        };
        const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_GENERAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &reference;
        render_pass = device.GetLogical().CreateRenderPass({
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .attachmentCount = 1,
            .pAttachments = &attachment,
            .subpassCount = 1,
            .pSubpasses = &subpass,
            .dependencyCount = 0,
            .pDependencies = nullptr,
        });
    }

    /// Makes a flat wall that stands in for the depth buffer of a game.
    void CreateDepth() {
        depth = CreateWrappedImage(allocator, {640, 360}, VK_FORMAT_R32_SFLOAT);
        depth_view = CreateWrappedImageView(device, depth, VK_FORMAT_R32_SFLOAT);
        // The same twice, so no interface is found, but the shader looks for one.
        picture = CreateWrappedImage(allocator, {1280, 720}, VK_FORMAT_R8G8B8A8_UNORM);
        picture_view = CreateWrappedImageView(device, picture, VK_FORMAT_R8G8B8A8_UNORM);
        scheduler.RequestOutsideRenderPassOperationContext();
        scheduler.Record([image = *depth, other = *picture](vk::CommandBuffer cmdbuf) {
            ClearColorImage(cmdbuf, image);
            ClearColorImage(cmdbuf, other);
        });
    }

    ~Presenter() {
        // As the renderer does it.
        scheduler.Finish();
        {
            std::scoped_lock lock{scheduler.submit_mutex};
            void(device.GetLogical().WaitIdle());
        }
        present.reset();
    }

    /// Shows a box that moves to the right in front of a row of posts.
    void Show(u32 width, u32 height) {
        Frame* const frame = present->GetRenderFrame();
        if (!frame->image || frame->width != width || frame->height != height) {
            scheduler.Finish();
            present->RecreateFrame(frame, width, height, swapchain.GetImageViewFormat(),
                                   *render_pass, true);
        }
        scheduler.RequestOutsideRenderPassOperationContext();
        const u32 position = (counter++ * 12) % (width - 200);
        scheduler.Record([frame, width, height, position, this](vk::CommandBuffer cmdbuf) {
            const VkClearValue background{.color = {.float32 = {0.1f, 0.2f, 0.3f, 1.0f}}};
            cmdbuf.BeginRenderPass(
                {
                    .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                    .pNext = nullptr,
                    .renderPass = *render_pass,
                    .framebuffer = *frame->framebuffer,
                    .renderArea = {{0, 0}, {width, height}},
                    .clearValueCount = 1,
                    .pClearValues = &background,
                },
                VK_SUBPASS_CONTENTS_INLINE);
            const auto fill = [&cmdbuf](u32 x, u32 y, u32 w, u32 h, std::array<float, 3> color) {
                const VkClearAttachment clear{
                    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                    .colorAttachment = 0,
                    .clearValue{.color = {.float32 = {color[0], color[1], color[2], 1.0f}}},
                };
                cmdbuf.ClearAttachments(clear, VkClearRect{{{static_cast<s32>(x),
                                                             static_cast<s32>(y)},
                                                            {w, h}},
                                                           0,
                                                           1});
            };
            for (u32 x = 20; x + 30 < width; x += 90) {
                fill(x, height / 4, 30, height / 2, {0.6f, 0.5f, 0.3f});
            }
            fill(position, height / 3, 120, height / 4, {0.9f, 0.2f, 0.2f});
            fill(position + 30, height / 3 + 20, 30, 40, {0.9f, 0.9f, 0.2f});
            cmdbuf.EndRenderPass();
        });
        if (depth) {
            CHECK(present->WantsScene(frame));
            // A camera that moves to the side.
            const RLMotion::Matrix camera{1.0, 0.0, 0.5, position * 0.001, //
                                          0.0, 1.0, 0.5, 0.0,              //
                                          0.0, 0.0, 0.0, 0.1,              //
                                          0.0, 0.0, 1.0, 0.0};
            present->AttachScene(frame, {.depth = *depth_view,
                                         .extent = {640, 360},
                                         .used_extent = {640, 360},
                                         .reversed = false,
                                         .picture = *picture_view,
                                         .picture_without_hud = *picture_view,
                                         .camera = camera});
        }
        last_tick = scheduler.Flush(*frame->render_ready);
        present->Present(frame);
    }

    struct Result {
        double seconds;
        double drawn;
    };

    /// Shows frames at a steady rate, and returns how long it took and how many were added.
    Result Play(double fps, int frames, u32 width, u32 height) {
        const u64 before = present->MotionFramesDrawn();
        const auto start = Clock::now();
        for (int i = 0; i < frames; ++i) {
            std::this_thread::sleep_until(
                start + std::chrono::duration_cast<Clock::duration>(
                            std::chrono::duration<double>{i / fps}));
            Show(width, height);
        }
        scheduler.WaitWorker();
        present->WaitPresent();
        const Result result{
            .seconds = std::chrono::duration<double>{Clock::now() - start}.count(),
            .drawn = static_cast<double>(present->MotionFramesDrawn() - before),
        };
        std::fprintf(stderr, "%ux%u at %.0f FPS: %d frames in %.2f s, %.0f drawn\n", width, height,
                     fps, frames, result.seconds, result.drawn);
        return result;
    }

    TestWindow window;
    std::shared_ptr<Common::DynamicLibrary> library;
    vk::InstanceDispatch dld;
    vk::Instance instance;
    vk::SurfaceKHR surface;
    Device device;
    MemoryAllocator allocator;
    StateTracker state_tracker;
    Scheduler scheduler;
    Swapchain swapchain;
    vk::RenderPass render_pass;
    vk::Image depth;
    vk::ImageView depth_view;
    vk::Image picture;
    vk::ImageView picture_view;
    std::optional<PresentManager> present;
    u32 counter{};
    u64 last_tick{};
};

} // Anonymous namespace

TEST_CASE("RLMotionScene: camera of the frame", "[video_core]") {
    // A point at x 0.25, y 0.5 of the used part, one unit away, 0.1 in the depth buffer.
    MotionScene scene{
        .extent = {200, 100},
        .used_extent = {100, 100},
        .crop = {0.0f, 1.0f, 0.5f, 0.0f},      // The left half, upside down
        .screen = {0.1f, 0.0f, 0.8f, 1.0f},    // With bars on the sides
        .camera = RLMotion::Matrix{1.0, 0.0, 0.25, 0.0, //
                                   0.0, 1.0, 0.25, 0.0, //
                                   0.0, 0.0, 0.1, 0.0,  //
                                   0.0, 0.0, 1.0, 0.0},
    };
    const auto place = [&scene](double x, double y, double z) {
        const auto camera = RLMotionScene::FrameCamera(scene);
        REQUIRE(camera);
        std::array<double, 4> result{};
        for (size_t i = 0; i < 4; ++i) {
            result[i] = (*camera)[i * 4] * x + (*camera)[i * 4 + 1] * y +
                        (*camera)[i * 4 + 2] * z + (*camera)[i * 4 + 3];
        }
        return std::array{result[0] / result[3], result[1] / result[3], result[2] / result[3]};
    };
    const auto normal = place(0.0, 0.0, 1.0);
    CHECK(normal[0] == Catch::Approx(0.1 + 0.8 * 0.5));
    CHECK(normal[1] == Catch::Approx(0.75));
    CHECK(normal[2] == Catch::Approx(0.9));
    scene.reversed = true;
    CHECK(place(0.0, 0.0, 1.0)[2] == Catch::Approx(0.1));
    scene.crop[2] = 0.0f;
    CHECK_FALSE(RLMotionScene::FrameCamera(scene));
}

TEST_CASE("RL-Motion: starts in a minimized window", "[.][present]") {
    const auto mode = GENERATE(Settings::RLMotionMode::MatchDisplay, Settings::RLMotionMode::Off);
    Settings::values.vsync_mode.SetValue(Settings::VSyncMode::Fifo);
    Settings::values.rl_motion.SetValue(mode);
    {
        Presenter presenter{960, 540, true};
        CHECK(presenter.Play(30.0, 30, 960, 540).seconds < 1.5);
        presenter.window.Minimize(false);
        // The first frames wait for the shaders.
        presenter.Play(30.0, 15, 960, 540);
        CHECK(presenter.swapchain.GetExtent().width == 960);
        const auto shown = presenter.Play(30.0, 30, 960, 540);
        CHECK(shown.seconds < 1.5);
        CHECK((shown.drawn > 20) == (mode != Settings::RLMotionMode::Off));
    }
    {
        // Closing without ever having been visible.
        Presenter presenter{960, 540, true};
        presenter.Show(960, 540);
    }
    Settings::values.rl_motion.SetValue(Settings::RLMotionMode::Off);
}

TEST_CASE("Video memory: the budget of a graphics card can be read", "[.][present]") {
    Presenter presenter{320, 180};
    const auto sample = presenter.device.ReadLocalBudget();
    if (!sample.valid) {
        SKIP("Needs a separate graphics card");
    }
    CHECK(sample.usage > 0);
    CHECK(sample.usage < sample.budget);
    CHECK(sample.budget <= sample.capacity);
}

TEST_CASE("FrameCounter: draws its numbers in the chosen corner", "[.][present]") {
    const auto position = GENERATE(Settings::FrameCounterPosition::Off,
                                   Settings::FrameCounterPosition::TopLeft,
                                   Settings::FrameCounterPosition::BottomRight);
    Settings::values.rl_motion.SetValue(Settings::RLMotionMode::Off);
    Settings::values.frame_counter.SetValue(position);
    constexpr VkExtent2D extent{1280, 720};
    constexpr u32 background = 0xFF000000;
    {
        Presenter presenter{320, 180};
        FrameCounter counter{presenter.allocator};
        const vk::Image image =
            CreateWrappedImage(presenter.allocator, extent, VK_FORMAT_B8G8R8A8_UNORM);
        const vk::Buffer buffer =
            CreateWrappedBuffer(presenter.allocator, extent.width * extent.height * sizeof(u32),
                                MemoryUsage::Download);
        presenter.scheduler.RequestOutsideRenderPassOperationContext();
        presenter.scheduler.Record([&](vk::CommandBuffer cmdbuf) {
            ClearColorImage(cmdbuf, *image);
            TransitionImageLayout(cmdbuf, *image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                  VK_IMAGE_LAYOUT_GENERAL);
            counter.Draw(cmdbuf, *image, VK_FORMAT_B8G8R8A8_UNORM, extent);
            TransitionImageLayout(cmdbuf, *image, VK_IMAGE_LAYOUT_GENERAL,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            DownloadColorImage(cmdbuf, *image, *buffer,
                               VkExtent3D{extent.width, extent.height, 1});
        });
        presenter.scheduler.Finish();
        buffer.Invalidate();

        const u32 scale = CounterPicture::Scale(extent.height);
        const auto expected = CounterPicture::Make({0, 0}, scale);
        const bool right = position == Settings::FrameCounterPosition::BottomRight;
        const u32 left = right ? extent.width - expected.width - 4 * scale : 4 * scale;
        const u32 top = right ? extent.height - expected.height - 4 * scale : 4 * scale;
        const auto mapped = buffer.Mapped();
        u32 wrong = 0;
        for (u32 y = 0; y < extent.height; ++y) {
            for (u32 x = 0; x < extent.width; ++x) {
                u32 pixel;
                std::memcpy(&pixel, &mapped[(size_t{y} * extent.width + x) * sizeof(u32)],
                            sizeof(pixel));
                const bool inside = position != Settings::FrameCounterPosition::Off &&
                                    x >= left && x < left + expected.width && y >= top &&
                                    y < top + expected.height;
                const u32 wanted =
                    inside ? expected.pixels[size_t{y - top} * expected.width + x - left]
                           : background;
                wrong += (pixel | 0xFF000000) != wanted ? 1 : 0;
            }
        }
        CHECK(wrong == 0);
    }
    Settings::values.frame_counter.SetValue(Settings::FrameCounterPosition::Off);
}

TEST_CASE("RL-Motion: can be switched on and off during a game", "[.][present]") {
    const bool async = GENERATE(false, true);
    const bool async_before = Settings::values.async_presentation.GetValue();
    Settings::values.async_presentation.SetValue(async);
    Settings::values.vsync_mode.SetValue(Settings::VSyncMode::Fifo);
    Settings::values.rl_motion.SetValue(Settings::RLMotionMode::Off);
    {
        Presenter presenter{960, 540};
        CHECK(presenter.Play(30.0, 30, 960, 540).drawn == 0);
        Settings::values.rl_motion.SetValue(Settings::RLMotionMode::MatchDisplay);
        // The first frames wait for the shaders.
        presenter.Play(30.0, 15, 960, 540);
        const auto on = presenter.Play(30.0, 60, 960, 540);
        CHECK(on.seconds < 2.4);
        CHECK(on.drawn > 45);
        Settings::values.rl_motion.SetValue(Settings::RLMotionMode::Off);
        presenter.Play(30.0, 5, 960, 540);
        CHECK(presenter.Play(30.0, 30, 960, 540).drawn == 0);
        // The frame pacing setting counts again.
        const auto pacing = Settings::values.frame_pacing_mode.GetValue();
        Settings::values.frame_pacing_mode.SetValue(Settings::FramePacingMode::Target_30);
        CHECK(presenter.Play(120.0, 60, 960, 540).seconds > 1.5);
        Settings::values.frame_pacing_mode.SetValue(pacing);
        Settings::values.rl_motion.SetValue(Settings::RLMotionMode::Double);
        presenter.Play(30.0, 5, 960, 540);
        CHECK(presenter.Play(30.0, 60, 960, 540).drawn > 45);
    }
    Settings::values.rl_motion.SetValue(Settings::RLMotionMode::Off);
    Settings::values.async_presentation.SetValue(async_before);
}

TEST_CASE("RL-Motion: presents drawn frames", "[.][present]") {
    // Follows the display that shows the window, which is expected to run at about 60 Hz.
    const auto vsync = GENERATE(Settings::VSyncMode::Fifo, Settings::VSyncMode::Mailbox,
                                Settings::VSyncMode::Immediate);
    std::fprintf(stderr, "VSync mode %d\n", static_cast<int>(vsync));
    Settings::values.vsync_mode.SetValue(vsync);
    Settings::values.rl_motion.SetValue(Settings::RLMotionMode::MatchDisplay);
    {
        Presenter presenter{1280, 720};
        // The first frames wait for the shaders.
        presenter.Play(30.0, 15, 1280, 720);
        const auto slow = presenter.Play(30.0, 120, 1280, 720);
        CHECK(slow.seconds < 4.3);
        CHECK(slow.drawn > 105);
        CHECK(slow.drawn < 130);

        const auto uneven = presenter.Play(45.0, 135, 1280, 720);
        CHECK(uneven.seconds < 3.3);
        CHECK(uneven.drawn > 85);

        const auto full = presenter.Play(60.0, 180, 1280, 720);
        CHECK(full.seconds < 3.4);
        CHECK(full.drawn < 20);

        presenter.CreateDepth();
        const auto deep = presenter.Play(30.0, 120, 1280, 720);
        CHECK(deep.seconds < 4.3);
        CHECK(deep.drawn > 105);

        presenter.window.Resize(960, 540);
        const auto resized = presenter.Play(30.0, 60, 960, 540);
        CHECK(resized.seconds < 2.4);
        CHECK(resized.drawn > 45);

        // Nothing can be shown while the window is minimized, but the game goes on.
        presenter.window.Minimize(true);
        CHECK(presenter.Play(30.0, 30, 960, 540).seconds < 1.5);
        presenter.window.Minimize(false);
        presenter.Play(30.0, 15, 960, 540);
        CHECK(presenter.Play(30.0, 30, 960, 540).drawn > 20);
        // Closing while minimized.
        presenter.window.Minimize(true);
        presenter.Show(960, 540);
    }
    Settings::values.rl_motion.SetValue(Settings::RLMotionMode::Off);
    {
        Presenter presenter{1280, 720};
        CHECK(presenter.Play(30.0, 60, 1280, 720).drawn == 0);
        presenter.window.Minimize(true);
        CHECK(presenter.Play(30.0, 30, 1280, 720).seconds < 1.5);
        presenter.window.Minimize(false);
        CHECK(presenter.Play(30.0, 30, 1280, 720).seconds < 1.5);
        presenter.window.Minimize(true);
        presenter.Show(1280, 720);
    }
}

TEST_CASE("Low latency: lines frames up with the display", "[.][present]") {
    // Stands in for the console: a frame starts on every tick. The display that shows the window is
    // expected to run at about 60 or 120 Hz, and nothing heavy may run next to this.
    using RL::RefreshLock;
    const int offset_ms = GENERATE(0, 5, 11);
    const bool multi_core = Settings::values.use_multi_core.GetValue();
    Settings::values.use_multi_core.SetValue(true);
    Settings::values.rl_low_latency.SetValue(true);
    RL::refresh_lock.Reset();
    RL::Latency::meter.Enable(true);
    {
        Presenter presenter{1280, 720};
        RLFrameTimer timer{presenter.scheduler, presenter.window};
        s64 tick = RL::Latency::Stamp() + offset_ms * 1'000'000;
        const auto play = [&](int ticks, bool lock) {
            double wait = 0.0;
            for (int i = 0; i < ticks; ++i) {
                Scheduler::WaitUntilPacedDeadline(Clock::time_point{
                    std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds{tick})});
                const s64 step = RL::refresh_lock.Tick(tick);
                CHECK(std::abs(step) <= 100'000);
                std::this_thread::sleep_for(std::chrono::milliseconds{4}); // The game's work
                const s64 queued = RL::Latency::Stamp();
                presenter.Show(1280, 720);
                timer.Submitted(presenter.last_tick, queued);
                presenter.scheduler.DispatchWork();
                tick += RefreshLock::TickNs + (lock ? step : 0);
                wait += RL::refresh_lock.WaitMs();
            }
            return wait / ticks;
        };
        play(180, false);
        const double before = play(120, false);
        play(300, true);
        const double after = play(120, true);
        const auto lag = RL::Latency::meter.Summarize();
        std::fprintf(stderr, "Offset %d ms: waited %.2f ms, lined up %.2f ms (%s), drawn after %.2f ms\n",
                     offset_ms, before, after, RL::refresh_lock.IsLocked() ? "locked" : "not locked",
                     lag.drawn_mean_ms);
        CHECK(before > 0.0);
        CHECK(after > 0.5);
        CHECK(after < 5.0);
        CHECK(RL::refresh_lock.IsLocked());
        CHECK(lag.drawn_mean_ms > 0.0);
        presenter.scheduler.WaitWorker();
        presenter.present->WaitPresent();
    }
    CHECK(RL::refresh_lock.WaitMs() == 0.0);
    RL::Latency::meter.Enable(false);
    Settings::values.rl_low_latency.SetValue(false);
    Settings::values.use_multi_core.SetValue(multi_core);
}

#endif
