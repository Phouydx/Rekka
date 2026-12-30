// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Starts and stops a tiny program the way the frontend does for Stop, Restart and closing the
// window. The null renderer is used, so no graphics card is needed.

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#ifdef _WIN32
#include <windows.h>
// After windows.h
#include <psapi.h>
#endif

#include "common/fs/fs_util.h"
#include "common/fs/path_util.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/cpu_manager.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/graphics_context.h"
#include "core/hle/service/am/applet_manager.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "video_core/dma_pusher.h"
#include "video_core/gpu.h"
#include "video_core/host1x/host1x.h"
#include "video_core/host1x/syncpoint_manager.h"

using namespace std::chrono_literals;

namespace {

class TestContext final : public Core::Frontend::GraphicsContext {};

class TestWindow final : public Core::Frontend::EmuWindow {
public:
    std::unique_ptr<Core::Frontend::GraphicsContext> CreateSharedContext() const override {
        return std::make_unique<TestContext>();
    }
    bool IsShown() const override {
        return false;
    }
};

/// Homebrew file whose only instruction is a branch to itself.
std::vector<u8> MakeEndlessProgram() {
    constexpr u32 page = 0x1000;
    std::vector<u8> nro(page * 3);
    const auto put = [&nro](std::size_t offset, u32 value) {
        std::memcpy(nro.data() + offset, &value, sizeof(value));
    };
    put(0x00, 0x14000020); // b 0x80, over the header
    put(0x04, 0x100);      // no MOD0 header there
    std::memcpy(nro.data() + 0x10, "NRO0", 4);
    put(0x18, page * 3);
    for (u32 segment = 0; segment < 3; ++segment) {
        put(0x20 + segment * 8, page * segment);
        put(0x24 + segment * 8, page);
    }
    put(0x80, 0x14000000); // b .
    return nro;
}

/// Memory that is reserved for this process, or zero where that is not known.
u64 ReservedMemory() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters))) {
        return counters.PagefileUsage;
    }
#endif
    return 0;
}

/// Points the data folder at a temporary folder, so that no real one is read or changed.
class TestSession {
public:
    TestSession()
        : folder{std::filesystem::temp_directory_path() /
                 ("rekka-stop-test-" +
                  std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))} {
        using Common::FS::RekkaPath;
        for (const auto path :
             {RekkaPath::AmiiboDir, RekkaPath::CacheDir, RekkaPath::ConfigDir, RekkaPath::CrashDumpsDir,
              RekkaPath::DumpDir, RekkaPath::KeysDir, RekkaPath::LoadDir, RekkaPath::LogDir,
              RekkaPath::NANDDir, RekkaPath::PlayTimeDir, RekkaPath::SaveDir, RekkaPath::ScreenshotsDir,
              RekkaPath::SDMCDir, RekkaPath::ShaderDir, RekkaPath::TASDir, RekkaPath::IconsDir}) {
            previous.emplace_back(path, Common::FS::GetRekkaPath(path));
            const auto target = folder / std::to_string(static_cast<int>(path));
            std::filesystem::create_directories(target);
            Common::FS::SetRekkaPath(path, target);
        }
        program = folder / "endless.nro";
        const auto bytes = MakeEndlessProgram();
        std::ofstream{program, std::ios::binary}.write(
            reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));

        backend = Settings::values.renderer_backend.GetValue();
        sink = Settings::values.sink_id.GetValue();
        Settings::values.sink_id.SetValue(Settings::AudioEngine::Null);
        Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Null);

        system.Initialize();
        system.SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
        system.SetFilesystem(std::make_shared<FileSys::RealVfsFilesystem>());
        system.GetFileSystemController().CreateFactories(*system.GetFilesystem());
    }

    ~TestSession() {
        Settings::values.renderer_backend.SetValue(backend);
        Settings::values.sink_id.SetValue(sink);
        for (const auto& [path, target] : previous) {
            Common::FS::SetRekkaPath(path, target);
        }
        std::error_code ignored;
        std::filesystem::remove_all(folder, ignored);
    }

    void Load() {
        Service::AM::FrontendAppletParameters params{
            .applet_id = Service::AM::AppletId::Application,
        };
        system.SetShuttingDown(false);
        REQUIRE(system.Load(window, Common::FS::PathToUTF8String(program), params) ==
                Core::SystemResultStatus::Success);
    }

    /// Runs the loaded program on its own thread like the frontend, and stops it after a while.
    template <typename Func>
    void RunAndStop(std::chrono::milliseconds duration, Func&& before_stop) {
        std::thread{[&] {
            system.RegisterHostThread();
            system.GPU().Start();
            system.GetCpuManager().OnGpuReady();
            if (duration > 0ms) {
                system.Run();
                std::this_thread::sleep_for(duration);
            }
            before_stop();
            system.ShutdownMainProcess();
        }}.join();
    }

    Core::System system;

private:
    std::filesystem::path folder;
    std::filesystem::path program;
    std::vector<std::pair<Common::FS::RekkaPath, std::filesystem::path>> previous;
    Settings::RendererBackend backend{};
    Settings::AudioEngine sink{};
    TestWindow window;
};

} // namespace

// One test, since the frontend also uses one system for all the games it runs
TEST_CASE("Stop: a program can be stopped and started again", "[core][stop]") {
    TestSession session;
    const auto run = [&session](std::chrono::milliseconds duration, auto&& before_stop) {
        session.Load();
        session.RunAndStop(duration, before_stop);
        REQUIRE_FALSE(session.system.IsPoweredOn());
    };

    run(1000ms, [] {});
    const u64 reserved = ReservedMemory();

    // The short ones stop while the services still start. Stopping while the shaders load is the
    // same as zero.
    for (const auto duration : {0ms, 20ms, 50ms, 100ms, 1000ms}) {
        run(duration, [] {});
    }

    // Paused
    for (const auto duration : {1000ms, 1ms}) {
        run(duration, [&] { session.system.Pause(); });
    }

    // Nothing keeps waiting for the GPU thread
    run(1000ms, [&] {
        auto& gpu = session.system.GPU();
        auto& syncpoints = session.system.Host1x().GetSyncpointManager();

        // Nothing ticks the GPU thread after the request, and nothing signals the syncpoint
        auto request = std::async(std::launch::async,
                                  [&] { gpu.WaitForSyncOperation(gpu.RequestFlush(0, 0)); });
        auto syncpoint = std::async(std::launch::async, [&] { syncpoints.WaitHost(1, 1000); });
        CHECK(request.wait_for(100ms) == std::future_status::timeout);
        CHECK(syncpoint.wait_for(0ms) == std::future_status::timeout);

        gpu.StopThread();
        CHECK(request.wait_for(5s) == std::future_status::ready);
        CHECK(syncpoint.wait_for(5s) == std::future_status::ready);

        // Services still send work until they are closed, more than the queue has space for
        auto late = std::async(std::launch::async, [&] {
            for (int i = 0; i < 5000; ++i) {
                gpu.PushGPUEntries(0, Tegra::CommandList{});
            }
            gpu.WaitForSyncOperation(gpu.RequestFlush(0, 0));
        });
        CHECK(late.wait_for(5s) == std::future_status::ready);
    });

    run(1000ms, [] {});

    // The page table of each program takes 4 GiB
    CHECK(ReservedMemory() < reserved + 0x8000'0000);
}
