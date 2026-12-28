// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// NVIDIA does not publish headers for DLSS 5. The names and values below were found by the
// projects SkywardTears (GPL-3.0-or-later), DLSS5-RTX-3080-laptop (MIT) and bevy_dlss5 (MIT).
// Ray Reconstruction is a public feature, its names are in NVIDIA's integration guide.

#include <array>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string_view>
#include <type_traits>
#include <utility>

#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#include "video_core/renderer_vulkan/present/neural_rendering.h"
#include "video_core/vulkan_common/vulkan_device.h"

#ifdef _WIN32
#include <windows.h>

#include "ngx_helper/ngx_helper.h"
#include "ngx_helper/ngx_helper_dll.h"
#endif

namespace Vulkan {

namespace {

template <typename Frame>
class UnavailableBackend final : public NeuralNetwork<Frame> {
public:
    explicit UnavailableBackend(std::string error_) : error{std::move(error_)} {}

    bool Record(VkCommandBuffer, const Frame&) override {
        return false;
    }
    void Release() override {}
    std::string Error() const override {
        return error;
    }

private:
    std::string error;
};

#ifdef _WIN32

constexpr int NGX_API_VERSION = 0x15;
constexpr int FEATURE_NEURAL_RENDERING = 18;
constexpr unsigned long long APPLICATION_ID = 231313132;
constexpr int FEATURE_RAY_RECONSTRUCTION = 13;
constexpr unsigned NOT_SUPPORTED = 0xBAD00001;
constexpr const char* MODEL_NAME = "nvngx_dlssnr.dll";
constexpr const char* RECONSTRUCTION_NAME = "nvngx_dlssd.dll";

bool Succeeded(unsigned result) {
    return (result & 0xFFF00000u) != 0xBAD00000u;
}

/// The driver's key and value store. It is a C++ object without a published header, so its virtual
/// functions are called by their position.
class Parameters {
public:
    void* handle{};

    void Set(const char* name, u32 value) const {
        Call<void (*)(void*, const char*, u32)>(4)(handle, name, value);
    }
    void Set(const char* name, int value) const {
        Call<void (*)(void*, const char*, int)>(3)(handle, name, value);
    }
    void Set(const char* name, float value) const {
        Call<void (*)(void*, const char*, float)>(6)(handle, name, value);
    }
    void Set(const char* name, void* value) const {
        Call<void (*)(void*, const char*, void*)>(0)(handle, name, value);
    }

    /// Checks the positions by reading values back.
    bool Verify() const {
        u32 number{};
        int integer{};
        float real{};
        void* pointer{};
        Set("EdenRL.U", 4000000000u);
        Set("EdenRL.I", -12345);
        Set("EdenRL.F", 1.25f);
        Set("EdenRL.P", handle);
        Call<unsigned (*)(void*, const char*, u32*)>(12)(handle, "EdenRL.U", &number);
        Call<unsigned (*)(void*, const char*, int*)>(11)(handle, "EdenRL.I", &integer);
        Call<unsigned (*)(void*, const char*, float*)>(14)(handle, "EdenRL.F", &real);
        Call<unsigned (*)(void*, const char*, void**)>(8)(handle, "EdenRL.P", &pointer);
        return number == 4000000000u && integer == -12345 && real == 1.25f && pointer == handle;
    }

private:
    template <typename Function>
    Function Call(size_t position) const {
        return reinterpret_cast<Function>((*static_cast<void***>(handle))[position]);
    }
};

struct ImageResource {
    VkImageView view;
    VkImage image;
    VkImageSubresourceRange range;
    VkFormat format;
    u32 width;
    u32 height;
    int type; ///< 0 for an image view
    bool writable;
};
static_assert(sizeof(ImageResource) == 56);

ImageResource MakeResource(const NeuralImage& image, VkExtent2D extent) {
    return {
        .view = image.view,
        .image = image.image,
        .range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        .format = image.format,
        .width = extent.width,
        .height = extent.height,
        .type = 0,
        .writable = image.writable,
    };
}

/// Where the driver looks for networks, and what it does with its messages.
struct FeatureInfo {
    const wchar_t* const* paths;
    u32 num_paths;
    void* internal;
    void(__cdecl* log)(const char* message, int level, int feature);
    int log_level;
    bool only_this_log;
};
static_assert(sizeof(FeatureInfo) == 40);

using CoreInit = unsigned(__cdecl*)(unsigned long long, const wchar_t*, VkInstance,
                                    VkPhysicalDevice, VkDevice, PFN_vkGetInstanceProcAddr,
                                    PFN_vkGetDeviceProcAddr, int, const void*);
using CoreParameters = unsigned(__cdecl*)(void**);

std::filesystem::path DriverCorePath() {
    wchar_t directory[MAX_PATH]{};
    DWORD size = sizeof(directory);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore",
                     L"FullPath", RRF_RT_REG_SZ, nullptr, directory, &size) != ERROR_SUCCESS) {
        return {};
    }
    return std::filesystem::path{directory} / L"_nvngx.dll";
}

std::filesystem::path ProgramFolder() {
    wchar_t executable[32768]{};
    GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
    return std::filesystem::path{executable}.parent_path();
}

/// The driver's part, started once per device and shared by all networks.
struct Core {
    Core() = default;
    Core(const Core&) = delete;
    Core& operator=(const Core&) = delete;
    ~Core() {
        if (shutdown) {
            int users{};
            shutdown(device, &users);
        }
    }

    VkDevice device{};
    CoreParameters allocate_parameters{};
    CoreParameters capability_parameters{};
    unsigned(__cdecl* destroy_parameters)(void*){};
    unsigned(__cdecl* create)(VkCommandBuffer, int, void*, void**){};
    unsigned(__cdecl* evaluate)(VkCommandBuffer, const void*, const void*, void*){};
    unsigned(__cdecl* release)(void*){};
    /// Only set when it has been started. The driver also writes how many users are left, which the
    /// public headers do not mention: without a place for the number it crashes.
    unsigned(__cdecl* shutdown)(VkDevice, int*){};
};

/// Returns nothing and sets the error when the driver cannot run networks.
std::shared_ptr<Core> LoadCore(const Device& device, const std::filesystem::path& folder,
                               std::string& error) {
    static std::mutex mutex;
    static std::weak_ptr<Core> current;
    std::scoped_lock lock{mutex};
    if (auto core = current.lock(); core && core->device == *device.GetLogical()) {
        return core;
    }
    if (!device.IsNeuralRenderingSupported()) {
        error = "needs an NVIDIA RTX graphics card with a current driver";
        return nullptr;
    }
    if (Settings::values.renderer_debug) {
        error = "does not work while graphics debugging is switched on";
        return nullptr;
    }
    const HMODULE module =
        LoadLibraryExW(DriverCorePath().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) {
        error = "the NVIDIA driver has no NGX, reinstall the driver";
        return nullptr;
    }
    auto core = std::make_shared<Core>();
    core->device = *device.GetLogical();
    const auto find = [module](auto& function, const char* name) {
        function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(
            GetProcAddress(module, name));
    };
    CoreInit init{};
    decltype(Core::shutdown) shutdown{};
    find(init, "NVSDK_NGX_VULKAN_Init_Ext2");
    find(shutdown, "NVSDK_NGX_VULKAN_Shutdown1");
    find(core->allocate_parameters, "NVSDK_NGX_VULKAN_AllocateParameters");
    find(core->capability_parameters, "NVSDK_NGX_VULKAN_GetCapabilityParameters");
    find(core->destroy_parameters, "NVSDK_NGX_VULKAN_DestroyParameters");
    find(core->create, "NVSDK_NGX_VULKAN_CreateFeature");
    find(core->evaluate, "NVSDK_NGX_VULKAN_EvaluateFeature");
    find(core->release, "NVSDK_NGX_VULKAN_ReleaseFeature");
    if (!init || !core->allocate_parameters) {
        error = "the NVIDIA driver is too old";
        return nullptr;
    }
    // The driver may keep the pointers.
    static std::array<std::wstring, 2> folders;
    static std::array<const wchar_t*, 2> paths;
    folders = {folder.wstring(), ProgramFolder().wstring()};
    paths = {folders[0].c_str(), folders[1].c_str()};
    static const FeatureInfo info{
        .paths = paths.data(),
        .num_paths = static_cast<u32>(paths.size()),
        .internal = nullptr,
        .log = [](const char* message, int, int) { LOG_DEBUG(Render_Vulkan, "NGX: {}", message); },
        .log_level = 1,
        .only_this_log = true,
    };
    const unsigned result =
        init(APPLICATION_ID, folder.c_str(), device.GetInstance(), device.GetPhysical(),
             core->device, device.GetInstanceProcAddr(),
             device.GetDispatchLoader().vkGetDeviceProcAddr, NGX_API_VERSION, &info);
    if (!Succeeded(result)) {
        error = fmt::format("the NVIDIA driver refused to start NGX ({:08X})", result);
        return nullptr;
    }
    core->shutdown = shutdown;
    current = core;
    return core;
}

/// The driver's key and value store of one network.
struct ParameterStore {
    explicit ParameterStore(std::shared_ptr<Core> core_, CoreParameters allocate)
        : core{std::move(core_)} {
        if (allocate) {
            result = allocate(&parameters.handle);
        }
    }
    ParameterStore(const ParameterStore&) = delete;
    ParameterStore& operator=(const ParameterStore&) = delete;
    ~ParameterStore() {
        if (parameters.handle && core->destroy_parameters) {
            core->destroy_parameters(parameters.handle);
        }
    }

    bool IsValid() const {
        return Succeeded(result) && parameters.handle && parameters.Verify();
    }

    const std::shared_ptr<Core> core;
    Parameters parameters;
    unsigned result{0xBAD00000};
};

/// DLSS 5, started once per device and shared by everything that draws effects.
struct Runtime {
    explicit Runtime(std::shared_ptr<Core> core)
        : device{core->device}, store{core, core->allocate_parameters} {}
    ~Runtime() {
        if (helper) {
            helper->shutdown(device);
            if (unload) {
                helper->unload();
            }
        }
    }

    const VkDevice device;
    ParameterStore store;
    const NgxHelper::Functions* helper{};
    bool unload{}; ///< The library did not work, so let the user replace its file
};

/// Unpacks the helper library, unless the same one is there already.
void WriteHelper(const std::filesystem::path& path) {
    const std::string_view wanted{reinterpret_cast<const char*>(NGX_HELPER_DLL),
                                  sizeof(NGX_HELPER_DLL)};
    std::ifstream present{path, std::ios::binary};
    const std::string content{std::istreambuf_iterator<char>{present}, {}};
    present.close();
    if (content != wanted) {
        std::ofstream{path, std::ios::binary}.write(wanted.data(),
                                                    static_cast<std::streamsize>(wanted.size()));
    }
}

/// Returns nothing and sets the error when DLSS 5 cannot be used.
std::shared_ptr<Runtime> LoadRuntime(const Device& device, const std::filesystem::path& folder,
                                     std::string& error) {
    const auto fail = [&error](std::string text) {
        LOG_ERROR(Render_Vulkan, "DLSS 5: {}", text);
        error = std::move(text);
        return nullptr;
    };
    std::error_code ec;
    auto model = folder / MODEL_NAME;
    if (!std::filesystem::exists(model, ec)) {
        model = ProgramFolder() / MODEL_NAME;
    }
    if (!std::filesystem::exists(model, ec)) {
        return fail("put nvngx_dlssnr.dll in " + Common::FS::PathToUTF8String(folder));
    }
    std::string core_error;
    auto core = LoadCore(device, folder, core_error);
    if (!core) {
        return fail(std::move(core_error));
    }
    auto runtime = std::make_shared<Runtime>(std::move(core));
    if (!runtime->store.IsValid()) {
        return fail(
            fmt::format("this NVIDIA driver is not supported yet ({:08X})", runtime->store.result));
    }

    const auto helper_path = folder / L"Rekka.nvngx.dll";
    WriteHelper(helper_path);
    const HMODULE helper = LoadLibraryW(helper_path.c_str());
    const auto get_functions = helper ? reinterpret_cast<NgxHelper::GetFunctions>(
                                            GetProcAddress(helper, NgxHelper::GET_FUNCTIONS_NAME))
                                      : nullptr;
    if (!get_functions) {
        return fail("cannot write or load " + Common::FS::PathToUTF8String(helper_path));
    }
    const auto* const functions = get_functions();
    if (const unsigned code = functions->load(model.c_str()); code != 0) {
        return fail(fmt::format("nvngx_dlssnr.dll cannot be loaded (Windows error {})", code));
    }
    const unsigned result =
        functions->init(0, folder.c_str(), device.GetInstance(), device.GetPhysical(),
                        *device.GetLogical(), reinterpret_cast<void*>(device.GetInstanceProcAddr()),
                        reinterpret_cast<void*>(device.GetDispatchLoader().vkGetDeviceProcAddr),
                        NGX_API_VERSION, nullptr);
    if (!Succeeded(result)) {
        if (result != NgxHelper::HELPER_CRASHED) {
            functions->unload();
        }
        return fail(
            fmt::format("nvngx_dlssnr.dll does not support this graphics card ({:08X})", result));
    }
    runtime->helper = functions;
    LOG_INFO(Render_Vulkan, "DLSS 5 is ready");
    return runtime;
}

class NgxBackend final : public NeuralBackend {
public:
    explicit NgxBackend(std::shared_ptr<Runtime> runtime_)
        : runtime{std::move(runtime_)}, params{runtime->store.parameters},
          helper{*runtime->helper} {}

    ~NgxBackend() override {
        Release();
    }

    bool Record(VkCommandBuffer cmdbuf, const NeuralFrame& frame) override {
        if (failed) {
            return false;
        }
        const bool create = !feature;
        SetValues(frame);
        if (create && !Create(cmdbuf, frame)) {
            return false;
        }

        const auto resource = [&frame](const NeuralImage& image) {
            return MakeResource(image, frame.extent);
        };
        ImageResource color = resource(frame.color);
        ImageResource depth = resource(frame.depth);
        ImageResource motion = resource(frame.motion);
        ImageResource output = resource(frame.output);
        params.Set("DLSSNR.Color", static_cast<void*>(&color));
        params.Set("DLSSNR.Depth", static_cast<void*>(&depth));
        params.Set("DLSSNR.MVec", static_cast<void*>(&motion));
        params.Set("DLSSNR.Output", static_cast<void*>(&output));
        params.Set("DLSSNR.ControlMask", static_cast<void*>(nullptr));
        params.Set("DLSSNR.DepthInverted", 1);
        params.Set("DLSSNR.Reset", create || frame.reset ? 1 : 0);
        params.Set("DLSSNR.MVecScaleX", 1.0f);
        params.Set("DLSSNR.MVecScaleY", 1.0f);
        for (const char* const name : {"Color", "Output", "Depth", "MVec"}) {
            const std::string prefix = fmt::format("DLSSNR.{}Subrect", name);
            params.Set((prefix + "BaseX").c_str(), 0u);
            params.Set((prefix + "BaseY").c_str(), 0u);
            params.Set((prefix + "Width").c_str(), frame.extent.width);
            params.Set((prefix + "Height").c_str(), frame.extent.height);
        }
        const unsigned result = helper.evaluate(cmdbuf, feature, params.handle);
        if (!Succeeded(result)) {
            Fail("stopped working", result);
            return false;
        }
        return true;
    }

    void Release() override {
        if (feature) {
            helper.release(std::exchange(feature, nullptr));
        }
        if (failed) {
            // Windows does not let the user replace the file while it is loaded.
            runtime.reset();
        }
    }

    std::string Error() const override {
        std::scoped_lock lock{error_mutex};
        return error;
    }

private:
    void SetValues(const NeuralFrame& frame) const {
        params.Set("DLSSNR.Enabled", 1);
        params.Set("DLSSNR.Width", frame.extent.width);
        params.Set("DLSSNR.Height", frame.extent.height);
        params.Set("DLSSNR.Hint.Render.Preset", frame.model);
        params.Set("DLSSNR.UICorrection", 1u);
        params.Set("DLSSNR.UseAutoMask", 1u);
        params.Set("DLSSNR.Style", 0u);
        // The effect blends the result itself, which also works between sizes.
        params.Set("DLSSNR.Intensity", 1.0f);
        params.Set("DLSSNR.LocalStructureStrength", frame.structure);
        params.Set("DLSSNR.LocalToneStrength", frame.tone);
        params.Set("DLSSNR.SkinStructureStrength", frame.skin);
    }

    bool Create(VkCommandBuffer cmdbuf, const NeuralFrame& frame) {
        params.Set("CreationNodeMask", 1u);
        params.Set("VisibilityNodeMask", 1u);
        params.Set("Width", frame.extent.width);
        params.Set("Height", frame.extent.height);
        params.Set("OutWidth", frame.extent.width);
        params.Set("OutHeight", frame.extent.height);
        params.Set("DLSSNR.OutputWidth", frame.extent.width);
        params.Set("DLSSNR.OutputHeight", frame.extent.height);
        const unsigned result =
            helper.create(cmdbuf, FEATURE_NEURAL_RENDERING, params.handle, &feature);
        if (!Succeeded(result) || !feature) {
            feature = nullptr;
            // NVIDIA's own file is limited to newer cards, so the file is the thing to change.
            Fail(result == NOT_SUPPORTED ? "this nvngx_dlssnr.dll does not support this graphics card"
                                         : "could not start on this graphics card",
                 result);
            return false;
        }
        LOG_INFO(Render_Vulkan, "DLSS 5 runs at {}x{}, model {}", frame.extent.width,
                 frame.extent.height, frame.model);
        return true;
    }

    void Fail(const char* text, unsigned result) {
        failed = true;
        // After a crash its threads may still be running.
        runtime->unload = result != NgxHelper::HELPER_CRASHED;
        std::scoped_lock lock{error_mutex};
        error = fmt::format("{} ({:08X})", text, result);
        LOG_ERROR(Render_Vulkan, "DLSS 5 {}", error);
    }

    std::shared_ptr<Runtime> runtime; ///< Gone once it failed and was released
    const Parameters params;
    const NgxHelper::Functions& helper;
    void* feature{};
    bool failed{};
    mutable std::mutex error_mutex;
    std::string error;
};

/// DLSS Ray Reconstruction. This one is public, so the driver finds and runs it.
class ReconstructionNetwork final : public ReconstructionBackend {
public:
    explicit ReconstructionNetwork(std::shared_ptr<Core> core, std::filesystem::path folder_)
        : folder{std::move(folder_)},
          store{core, core->capability_parameters ? core->capability_parameters
                                                  : core->allocate_parameters},
          params{store.parameters} {
        if (!store.IsValid() || !core->create || !core->evaluate || !core->release) {
            Fail("this NVIDIA driver is not supported yet", store.result);
        }
    }

    ~ReconstructionNetwork() override {
        Release();
    }

    bool Record(VkCommandBuffer cmdbuf, const ReconstructionFrame& frame) override {
        if (failed) {
            return false;
        }
        const bool create = !feature;
        if (create && !Create(cmdbuf, frame)) {
            return false;
        }
        const auto resource = [&frame](const NeuralImage& image) {
            return MakeResource(image, frame.extent);
        };
        ImageResource light = resource(frame.light);
        ImageResource depth = resource(frame.depth);
        ImageResource motion = resource(frame.motion);
        ImageResource normal = resource(frame.normal);
        ImageResource diffuse = resource(frame.diffuse);
        ImageResource specular = resource(frame.specular);
        ImageResource output = resource(frame.output);
        params.Set("Color", static_cast<void*>(&light));
        params.Set("Output", static_cast<void*>(&output));
        params.Set("Depth", static_cast<void*>(&depth));
        params.Set("MotionVectors", static_cast<void*>(&motion));
        params.Set("GBuffer.Normals", static_cast<void*>(&normal));
        // White is also a rough surface.
        params.Set("GBuffer.Roughness", static_cast<void*>(&diffuse));
        params.Set("DLSS.Input.DiffuseAlbedo", static_cast<void*>(&diffuse));
        params.Set("DLSS.Input.SpecularAlbedo", static_cast<void*>(&specular));
        params.Set("Reset", create || frame.reset ? 1 : 0);
        params.Set("Jitter.Offset.X", 0.0f);
        params.Set("Jitter.Offset.Y", 0.0f);
        params.Set("MV.Scale.X", 1.0f);
        params.Set("MV.Scale.Y", 1.0f);
        params.Set("DLSS.Pre.Exposure", 1.0f);
        params.Set("DLSS.Exposure.Scale", 1.0f);
        params.Set("DLSS.Render.Subrect.Dimensions.Width", frame.extent.width);
        params.Set("DLSS.Render.Subrect.Dimensions.Height", frame.extent.height);
        params.Set("FrameTimeDeltaInMsec", frame.milliseconds);
        const unsigned result = store.core->evaluate(cmdbuf, feature, params.handle, nullptr);
        if (!Succeeded(result)) {
            Fail("stopped working", result);
            return false;
        }
        return true;
    }

    void Release() override {
        if (feature) {
            store.core->release(std::exchange(feature, nullptr));
        }
    }

    std::string Error() const override {
        std::scoped_lock lock{error_mutex};
        return error;
    }

private:
    bool Create(VkCommandBuffer cmdbuf, const ReconstructionFrame& frame) {
        constexpr int HDR = 1 << 0;
        constexpr int MOTION_LOW_RESOLUTION = 1 << 1;
        constexpr int DEPTH_INVERTED = 1 << 3;
        constexpr int ALPHA = 1 << 7;
        constexpr int SAME_SIZE = 5;
        params.Set("CreationNodeMask", 1u);
        params.Set("VisibilityNodeMask", 1u);
        params.Set("Width", frame.extent.width);
        params.Set("Height", frame.extent.height);
        params.Set("OutWidth", frame.extent.width);
        params.Set("OutHeight", frame.extent.height);
        params.Set("PerfQualityValue", SAME_SIZE);
        params.Set("DLSS.Feature.Create.Flags",
                   HDR | MOTION_LOW_RESOLUTION | DEPTH_INVERTED | ALPHA);
        params.Set("DLSS.Enable.Output.Subrects", 0);
        params.Set("DLSS.Denoise.Mode", 1);
        params.Set("DLSS.Roughness.Mode", 0u);
        params.Set("DLSS.Use.HW.Depth", 1u);
        const unsigned result =
            store.core->create(cmdbuf, FEATURE_RAY_RECONSTRUCTION, params.handle, &feature);
        if (!Succeeded(result) || !feature) {
            feature = nullptr;
            std::error_code ec;
            if (std::filesystem::exists(folder / RECONSTRUCTION_NAME, ec)) {
                Fail("could not start on this graphics card", result);
            } else {
                Fail("put nvngx_dlssd.dll in " + Common::FS::PathToUTF8String(folder), result);
            }
            return false;
        }
        LOG_INFO(Render_Vulkan, "Ray Reconstruction runs at {}x{}", frame.extent.width,
                 frame.extent.height);
        return true;
    }

    void Fail(const std::string& text, unsigned result) {
        failed = true;
        std::scoped_lock lock{error_mutex};
        error = fmt::format("{} ({:08X})", text, result);
        LOG_ERROR(Render_Vulkan, "Ray Reconstruction: {}", error);
    }

    const std::filesystem::path folder;
    const ParameterStore store;
    const Parameters params;
    void* feature{};
    bool failed{};
    mutable std::mutex error_mutex;
    std::string error;
};

#endif

} // Anonymous namespace

std::unique_ptr<NeuralBackend> CreateNeuralBackend(
    [[maybe_unused]] const Device& device, [[maybe_unused]] const std::filesystem::path& folder) {
#ifdef _WIN32
    static std::mutex mutex;
    static std::weak_ptr<Runtime> current;
    std::scoped_lock lock{mutex};
    auto runtime = current.lock();
    if (!runtime || runtime->device != *device.GetLogical()) {
        std::string error;
        runtime = LoadRuntime(device, folder, error);
        if (!runtime) {
            return std::make_unique<UnavailableBackend<NeuralFrame>>(std::move(error));
        }
        current = runtime;
    }
    return std::make_unique<NgxBackend>(std::move(runtime));
#else
    return std::make_unique<UnavailableBackend<NeuralFrame>>("only works on Windows for now");
#endif
}

std::unique_ptr<ReconstructionBackend> CreateReconstructionBackend(
    [[maybe_unused]] const Device& device, [[maybe_unused]] const std::filesystem::path& folder) {
#ifdef _WIN32
    std::string error;
    if (auto core = LoadCore(device, folder, error)) {
        return std::make_unique<ReconstructionNetwork>(std::move(core), folder);
    }
    LOG_ERROR(Render_Vulkan, "Ray Reconstruction: {}", error);
    return std::make_unique<UnavailableBackend<ReconstructionFrame>>(std::move(error));
#else
    return std::make_unique<UnavailableBackend<ReconstructionFrame>>(
        "only works on Windows for now");
#endif
}

} // namespace Vulkan
