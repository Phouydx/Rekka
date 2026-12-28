// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>

#include "common/logging.h"
#include "common/redline.h"
#include "common/rl_latency.h"
#include "common/rl_refresh_lock.h"
#include "common/thread.h"
#include "core/frontend/emu_window.h"
#include "video_core/renderer_vulkan/rl_frame_timer.h"
#include "video_core/renderer_vulkan/vk_master_semaphore.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Vulkan {

#ifdef _WIN32
namespace {

/// Waits for the refreshes of the monitor that shows a window. The functions are part of Windows
/// (gdi32.dll), but their header only comes with the driver kit.
class VBlankWaiter {
    struct OpenAdapter {
        HDC hdc;
        UINT adapter;
        LUID luid;
        UINT source;
    };
    struct CloseAdapter {
        UINT adapter;
    };
    struct WaitForVBlank {
        UINT adapter;
        UINT device;
        UINT source;
    };

public:
    VBlankWaiter() {
        const HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
        if (gdi == nullptr) {
            return;
        }
        open = Load<OpenAdapter>(gdi, "D3DKMTOpenAdapterFromHdc");
        close = Load<CloseAdapter>(gdi, "D3DKMTCloseAdapter");
        wait = Load<WaitForVBlank>(gdi, "D3DKMTWaitForVerticalBlankEvent");
    }

    ~VBlankWaiter() {
        Close();
    }

    /// Switches to the monitor that shows the window. Returns its refresh rate, or zero.
    double Open(HWND window) {
        Close();
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        if (!open || !close || !wait || !GetMonitorInfoW(monitor, &info) ||
            !EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) ||
            mode.dmDisplayFrequency <= 1) {
            return 0.0;
        }
        OpenAdapter args{};
        args.hdc = CreateDCW(info.szDevice, info.szDevice, nullptr, nullptr);
        if (args.hdc == nullptr) {
            return 0.0;
        }
        const LONG status = open(&args);
        DeleteDC(args.hdc);
        if (status != 0) {
            return 0.0;
        }
        adapter = args.adapter;
        source = args.source;
        frequency = mode.dmDisplayFrequency;
        // Windows rounds 59.94 Hz and its multiples down.
        return frequency % 10 == 9 ? (frequency + 1) * 1000.0 / 1001.0 : frequency;
    }

    /// Returns true when the window has moved to another monitor or the refresh rate was changed.
    bool Changed(HWND window) const {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        return MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) != monitor ||
               !GetMonitorInfoW(monitor, &info) ||
               !EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) ||
               mode.dmDisplayFrequency != frequency;
    }

    bool Wait() const {
        WaitForVBlank args{.adapter = adapter, .device = 0, .source = source};
        return adapter != 0 && wait(&args) == 0;
    }

private:
    template <typename T>
    using Function = LONG(WINAPI*)(T*);

    template <typename T>
    static Function<T> Load(HMODULE module, const char* name) {
        return reinterpret_cast<Function<T>>(
            reinterpret_cast<void*>(GetProcAddress(module, name)));
    }

    void Close() {
        if (adapter != 0) {
            CloseAdapter args{.adapter = adapter};
            close(&args);
            adapter = 0;
        }
    }

    Function<OpenAdapter> open{};
    Function<CloseAdapter> close{};
    Function<WaitForVBlank> wait{};
    HMONITOR monitor{};
    DWORD frequency{};
    UINT adapter{};
    UINT source{};
};

} // Anonymous namespace
#endif

RLFrameTimer::RLFrameTimer(Scheduler& scheduler_, Core::Frontend::EmuWindow& window_)
    : scheduler{scheduler_}, window{window_},
      frame_thread{[this](std::stop_token token) { FrameThread(token); }} {
#ifdef _WIN32
    if (Settings::LowLatencyActive()) {
        display_thread = std::jthread{[this](std::stop_token token) { DisplayThread(token); }};
    }
#endif
}

RLFrameTimer::~RLFrameTimer() = default;

void RLFrameTimer::Submitted(u64 tick, s64 queued_at_ns) {
    if (queued_at_ns == 0) {
        return;
    }
    std::scoped_lock lock{mutex};
    if (device_lost) {
        return;
    }
    frames.emplace_back(tick, queued_at_ns);
    cv.notify_one();
}

void RLFrameTimer::FrameThread(std::stop_token token) {
    Common::SetCurrentThreadName("RLFrameTimer");
    while (true) {
        std::pair<u64, s64> frame;
        {
            std::unique_lock lock{mutex};
            cv.wait(lock, token, [this] { return !frames.empty(); });
            if (token.stop_requested()) {
                return;
            }
            frame = frames.front();
            frames.pop_front();
        }
        try {
            scheduler.GetMasterSemaphore().Wait(frame.first);
        } catch (const vk::Exception&) {
            // The device is lost, which the renderer reports.
            std::scoped_lock lock{mutex};
            device_lost = true;
            return;
        }
        RL::Latency::meter.RecordDrawn(frame.second);
        RL::refresh_lock.FrameReady(RL::Latency::Stamp());
    }
}

void RLFrameTimer::DisplayThread(std::stop_token token) {
#ifdef _WIN32
    Common::SetCurrentThreadName("RLDisplayTimer");
    Common::SetCurrentThreadPriority(Common::ThreadPriority::VeryHigh);
    const auto hwnd = static_cast<HWND>(window.GetWindowInfo().render_surface);
    VBlankWaiter waiter;
    RL::RefreshTracker tracker{60.0};
    bool opened = false;
    auto next_check = std::chrono::steady_clock::now();
    while (!token.stop_requested()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_check) {
            next_check = now + std::chrono::seconds{1};
            if (!opened || waiter.Changed(hwnd)) {
                RL::refresh_lock.SetDisplay(0, 0);
                const double hz = waiter.Open(hwnd);
                opened = hz > 0.0;
                if (opened) {
                    tracker = RL::RefreshTracker{hz};
                    LOG_INFO(Render_Vulkan, "Lining frames up with a {:.2f} Hz display", hz);
                }
            }
        }
        if (!opened || !waiter.Wait()) {
            // The monitor sleeps or was unplugged. Look again at the next check.
            opened = false;
            RL::refresh_lock.SetDisplay(0, 0);
            std::this_thread::sleep_for(std::chrono::milliseconds{100});
            continue;
        }
        if (std::chrono::steady_clock::now() - now < std::chrono::microseconds{500}) {
            // Without a picture on the monitor there may be nothing to wait for. A real refresh can
            // also be this close, and then only the next one counts.
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
            continue;
        }
        tracker.Refresh(RL::Latency::Stamp());
        RL::refresh_lock.SetDisplay(tracker.LastNs(), tracker.PeriodNs());
    }
    RL::refresh_lock.SetDisplay(0, 0);
#endif
}

} // namespace Vulkan
