// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <fmt/format.h>

#include "common/dynamic_library.h"
// Has to come before the Vulkan headers, X11 defines a macro named Success.
#include "video_core/renderer_vulkan/vk_state_tracker.h"

#include "video_core/effects/effect_library.h"
#include "video_core/renderer_vulkan/capture_shader.h"
#include "video_core/renderer_vulkan/hud_capture.h"
#include "video_core/renderer_vulkan/present/effect_chain.h"
#include "video_core/renderer_vulkan/present/neural_rendering.h"
#include "video_core/renderer_vulkan/present/util.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_instance.h"
#include "video_core/vulkan_common/vulkan_library.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

using namespace Vulkan;
using namespace VideoCore::Effects;

namespace {

constexpr u32 WIDTH = 128;
constexpr u32 HEIGHT = 64;
using Color = std::array<u8, 4>;
using Picture = std::vector<Color>;

int validation_errors = 0;

VkBool32 VKAPI_PTR CountErrors(VkDebugUtilsMessageSeverityFlagBitsEXT,
                               VkDebugUtilsMessageTypeFlagsEXT,
                               const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    ++validation_errors;
    UNSCOPED_INFO(data->pMessage);
    std::fprintf(stderr, "%s\n", data->pMessage);
    return VK_FALSE;
}

/// A Vulkan device without a window. Set EDEN_TEST_VALIDATION=1 to run with validation.
struct Gpu {
    static Gpu* Get() {
        static const std::unique_ptr<Gpu> gpu = []() -> std::unique_ptr<Gpu> {
            try {
                return std::make_unique<Gpu>();
            } catch (const std::exception& exception) {
                std::fprintf(stderr, "No usable Vulkan device: %s\n", exception.what());
                return nullptr;
            }
        }();
        return gpu.get();
    }

    Gpu()
        : validation{std::getenv("EDEN_TEST_VALIDATION") != nullptr}, library{OpenLibrary()},
          instance{CreateInstance(*library, dld, VK_API_VERSION_1_1,
                                  Core::Frontend::WindowSystemType::Headless, validation)} {
        if (validation) {
            messenger = instance.CreateDebugUtilsMessenger({
                .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
                .pNext = nullptr,
                .flags = 0,
                .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
                .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
                .pfnUserCallback = CountErrors,
                .pUserData = nullptr,
            });
        }
        const auto devices = instance.EnumeratePhysicalDevices();
        if (devices.empty()) {
            throw std::runtime_error("no device");
        }
        device.emplace(*instance, vk::PhysicalDevice(devices[0], dld), VK_NULL_HANDLE, dld);
        allocator.emplace(*device);
        scheduler.emplace(*device, state_tracker);
        // Do not count what creating the device reported.
        validation_errors = 0;
    }

    ~Gpu() {
        scheduler->Finish();
    }

    bool validation;
    std::shared_ptr<Common::DynamicLibrary> library;
    vk::InstanceDispatch dld;
    vk::Instance instance;
    vk::DebugUtilsMessenger messenger;
    std::optional<Device> device;
    std::optional<MemoryAllocator> allocator;
    StateTracker state_tracker;
    std::optional<Scheduler> scheduler;
};

struct Fixture {
    explicit Fixture(Gpu& gpu_)
        : gpu{gpu_}, root{std::filesystem::temp_directory_path() / "eden-rl-effect-chain-test"} {
        std::filesystem::remove_all(root);
        library.emplace(root);
        chain.emplace(*gpu.device, *gpu.allocator, *gpu.scheduler, *library);
    }
    ~Fixture() {
        chain.reset();
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    void AddFile(const std::string& name, std::string_view text) {
        std::ofstream{root / "shaders" / name, std::ios::binary} << text;
        library->Rescan();
    }

    void Enable(std::vector<TechniqueId> techniques) {
        Preset preset = library->GetPreset();
        preset.techniques = std::move(techniques);
        library->SetPreset(std::move(preset));
    }

    /// Sends a picture through the effects and reads the result back.
    Picture Run(const Picture& input, int frames = 1, const SceneDepth* depth = nullptr,
                const HudPicture* hud = nullptr, const PictureId& id = {}) {
        constexpr VkFormat format = VK_FORMAT_A8B8G8R8_UNORM_PACK32;
        vk::Image source = CreateWrappedImage(*gpu.allocator, extent, format);
        vk::ImageView source_view = CreateWrappedImageView(*gpu.device, source, format);
        UploadImage(*gpu.device, *gpu.allocator, *gpu.scheduler, source, extent, format,
                    {input.data()->data(), input.size() * 4});
        VkImage image{};
        for (int i = 0; i < frames; ++i) {
            image = *source;
            VkImageView view = *source_view;
            chain->Draw(&image, &view, extent, depth, hud, true, id);
        }
        processed = image != *source;
        if (!processed) {
            gpu.scheduler->Finish();
            return input;
        }
        const vk::Buffer buffer =
            CreateWrappedBuffer(*gpu.allocator, input.size() * 4, MemoryUsage::Download);
        gpu.scheduler->RequestOutsideRenderPassOperationContext();
        gpu.scheduler->Record([&](vk::CommandBuffer cmdbuf) {
            DownloadColorImage(cmdbuf, image, *buffer, {extent.width, extent.height, 1});
        });
        gpu.scheduler->Finish();
        buffer.Invalidate();
        Picture output(input.size());
        std::memcpy(output.data(), buffer.Mapped().data(), input.size() * 4);
        return output;
    }

    Gpu& gpu;
    VkExtent2D extent{WIDTH, HEIGHT};
    std::filesystem::path root;
    std::optional<EffectLibrary> library;
    std::optional<EffectChain> chain;
    bool processed{};
};

Picture MakePicture(const std::function<Color(u32, u32)>& color) {
    Picture picture;
    for (u32 y = 0; y < HEIGHT; ++y) {
        for (u32 x = 0; x < WIDTH; ++x) {
            picture.push_back(color(x, y));
        }
    }
    return picture;
}

Picture Gradient() {
    return MakePicture([](u32 x, u32 y) {
        return Color{static_cast<u8>(x * 2), static_cast<u8>(y * 4), 128, 255};
    });
}

int LargestDifference(const Picture& a, const Picture& b) {
    int result = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
            result = (std::max)(result, std::abs(a[i][c] - b[i][c]));
        }
    }
    return result;
}

constexpr const char* HEADER = "#include \"ReShade.fxh\"\n";

} // Anonymous namespace

#define REQUIRE_GPU()                                                                              \
    Gpu* const gpu = Gpu::Get();                                                                   \
    if (!gpu) {                                                                                    \
        SKIP("no Vulkan device");                                                                  \
    }                                                                                              \
    Fixture fixture(*gpu)

TEST_CASE("Effect chain: does nothing without effects", "[vulkan]") {
    REQUIRE_GPU();
    REQUIRE(fixture.Run(Gradient()) == Gradient());
    REQUIRE(!fixture.processed);
    fixture.Enable({{"Absent", "Absent.fx"}});
    fixture.Run(Gradient());
    REQUIRE(!fixture.processed);
    REQUIRE(fixture.library->Messages().find("Absent.fx") != std::string::npos);
}

TEST_CASE("Effect chain: broken effects report an error and nothing else", "[vulkan]") {
    REQUIRE_GPU();
    const std::string body = "void VS(uint id : SV_VertexID, out float4 p : SV_Position) "
                             "{ p = float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1); }\n"
                             "float4 PS(float4 p : SV_Position) : SV_Target { return 0; }\n"
                             "technique T { pass { VertexShader = VS; PixelShader = PS; } }\n";
    fixture.AddFile("size.fx", "texture A { Width = 999999; Height = 999999; };\n" + body);
    fixture.AddFile("bytes.fx", "#include \"\xB2\xE2.fxh\"\n" + body);
    fixture.AddFile("storage.fx", "texture B : COLOR; storage sB { Texture = B; };\n"
                                  "[numthreads(1, 1, 1)] void CS() { tex2Dstore(sB, 0, 0); }\n"
                                  "technique T { pass { ComputeShader = CS; DispatchSizeX = 1; "
                                  "DispatchSizeY = 1; } }\n");
    const auto outside = fixture.root.parent_path() / "eden-rl-outside.fxh";
    std::ofstream{outside} << "// nothing\n";
    fixture.AddFile("outside.fx", "#include \"../../eden-rl-outside.fxh\"\n" + body);
    fixture.AddFile("absolute.fx", "#include \"" + PathToString(outside) + "\"\n" + body);
    const Picture input = Gradient();
    for (const char* name : {"size.fx", "bytes.fx", "storage.fx", "outside.fx", "absolute.fx"}) {
        fixture.Enable({{"T", name}});
        CHECK(fixture.Run(input) == input);
        INFO(name << ": " << fixture.library->Messages());
        CHECK(fixture.library->Messages().find("error") != std::string::npos);
    }
    std::filesystem::remove(outside);
}

TEST_CASE("Effect library: keeps the settings of a game that were switched off", "[video_core]") {
    const auto root = std::filesystem::temp_directory_path() / "eden-rl-effect-library-test";
    std::filesystem::remove_all(root);
    {
        EffectLibrary library{root};
        library.SetProgram(0x123);
        library.SetGamePreset(true);
        library.SetValue("a.fx", "Strength", {0.25});
        library.SetGamePreset(false);
        CHECK(library.GetPreset().values.empty());
        library.SetGamePreset(true);
        CHECK(library.GetPreset().values["a.fx"]["Strength"] == std::vector{0.25});
    }
    std::filesystem::remove_all(root);
}

TEST_CASE("Effect chain: keeps position and orientation", "[vulkan]") {
    REQUIRE_GPU();
    fixture.AddFile("Copy.fx", std::string{HEADER} + R"(
float4 PS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ return tex2D(ReShade::BackBuffer, uv); }
technique Copy { pass { VertexShader = PostProcessVS; PixelShader = PS; } })");
    fixture.Enable({{"Copy", "Copy.fx"}});
    REQUIRE(fixture.Run(Gradient()) == Gradient());
    REQUIRE(fixture.processed);
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Effect chain: runs in preset order and follows values", "[vulkan]") {
    REQUIRE_GPU();
    fixture.AddFile("Math.fx", std::string{HEADER} + R"(
uniform float Amount = 0.25;
float4 AddPS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ return tex2D(ReShade::BackBuffer, uv) + Amount; }
float4 HalfPS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ return tex2D(ReShade::BackBuffer, uv) * 0.5; }
technique Add { pass { VertexShader = PostProcessVS; PixelShader = AddPS; } }
technique Half { pass { VertexShader = PostProcessVS; PixelShader = HalfPS; } })");
    const auto gray = MakePicture([](u32, u32) { return Color{100, 100, 100, 255}; });
    const TechniqueId add{"Add", "Math.fx"};
    const TechniqueId half{"Half", "Math.fx"};
    fixture.Enable({add, half});
    REQUIRE(std::abs(fixture.Run(gray)[0][0] - 82) <= 1);
    fixture.Enable({half, add});
    REQUIRE(std::abs(fixture.Run(gray)[0][0] - 114) <= 1);
    fixture.library->SetValue("Math.fx", "Amount", {0.0});
    REQUIRE(std::abs(fixture.Run(gray)[0][0] - 50) <= 1);
    fixture.library->SetEnabled(false);
    REQUIRE(fixture.Run(gray) == gray);
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Effect chain: a picture that is shown again is not worked on again", "[vulkan]") {
    REQUIRE_GPU();
    fixture.AddFile("Count.fx", std::string{HEADER} + R"(
uniform float Amount = 0.0;
texture Seen { Width = 1; Height = 1; Format = R32F; };
sampler sSeen { Texture = Seen; };
float CountPS(float4 p : SV_Position) : SV_Target { return 10.0 / 255.0; }
float4 ShowPS(float4 p : SV_Position) : SV_Target
{ return float4(tex2Dfetch(sSeen, int2(0, 0)).xxx + Amount, 1); }
technique Count
{
    pass { VertexShader = PostProcessVS; PixelShader = CountPS; RenderTarget = Seen;
           BlendEnable = true; SrcBlend = ONE; DestBlend = ONE; }
    pass { VertexShader = PostProcessVS; PixelShader = ShowPS; }
})");
    fixture.Enable({{"Count", "Count.fx"}});
    const auto run = [&](const PictureId& id) {
        return (fixture.Run(Gradient(), 1, nullptr, nullptr, id)[0][0] + 5) / 10;
    };
    CHECK(run({0x1000, 5}) == 1);
    CHECK(run({0x1000, 5}) == 1); // A screenshot
    CHECK(run({0x1000, 5}) == 1); // Something over the game changed
    CHECK(run({0x2000, 6}) == 2);
    CHECK(run({0x1000, 7}) == 3);
    CHECK(run({0x1000, 8}) == 4);
    CHECK(run({0x3000, 9}) == 5);
    // The menu has to work while the game is paused.
    fixture.library->SetValue("Count.fx", "Amount", {0.0});
    CHECK(run({0x3000, 9}) == 6);
    CHECK(run({0x3000, 9, 1}) == 7); // Another anti-aliasing
    // Without the time nothing is known.
    CHECK(run({}) == 8);
    CHECK(run({}) == 9);
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Effect chain: supports compute, mipmaps, sRGB, stencil and history", "[vulkan]") {
    REQUIRE_GPU();
    fixture.AddFile("Features.fx", std::string{HEADER} + R"(
texture Target { Width = 64; Height = 64; Format = RGBA16F; MipLevels = 7; };
sampler sTarget { Texture = Target; };
storage wTarget { Texture = Target; };
[numthreads(8, 8, 1)]
void FillCS(uint3 id : SV_DispatchThreadID)
{ tex2Dstore(wTarget, id.xy, id.x < 32 ? float4(1, 0, 0, 1) : float4(0, 1, 0, 1)); }
float4 AveragePS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ return tex2Dlod(sTarget, float4(uv, 0, 6)); }
technique Mips
{
    pass { ComputeShader = FillCS; DispatchSizeX = 8; DispatchSizeY = 8; }
    pass { VertexShader = PostProcessVS; PixelShader = AveragePS; }
}

sampler sLinear { Texture = ReShade::BackBufferTex; SRGBTexture = true; };
float4 LinearPS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ return tex2D(sLinear, uv); }
technique Srgb { pass { VertexShader = PostProcessVS; PixelShader = LinearPS; SRGBWriteEnable = true; } }

float4 LeftPS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ if (uv.x > 0.5) discard; return tex2D(ReShade::BackBuffer, uv); }
float4 BlackPS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target { return 0; }
technique Stencil
{
    pass { VertexShader = PostProcessVS; PixelShader = LeftPS;
           StencilEnable = true; StencilPass = REPLACE; StencilRef = 1; }
    pass { VertexShader = PostProcessVS; PixelShader = BlackPS;
           StencilEnable = true; StencilFunc = EQUAL; StencilRef = 1; }
}

texture Count { Width = 1; Height = 1; Format = R32F; };
sampler sCount { Texture = Count; };
float OnePS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target { return 1.0 / 255.0; }
float4 CountPS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ return tex2D(sCount, uv).x; }
technique History
{
    pass { VertexShader = PostProcessVS; PixelShader = OnePS; RenderTarget = Count;
           BlendEnable = true; SrcBlend = ONE; DestBlend = ONE; }
    pass { VertexShader = PostProcessVS; PixelShader = CountPS; }
})");
    const auto gray = MakePicture([](u32, u32) { return Color{100, 100, 100, 255}; });

    fixture.Enable({{"Mips", "Features.fx"}});
    const auto average = fixture.Run(gray)[WIDTH + 5];
    INFO(fixture.library->Messages());
    REQUIRE(std::abs(average[0] - 128) <= 1);
    REQUIRE(std::abs(average[1] - 128) <= 1);

    fixture.Enable({{"Srgb", "Features.fx"}});
    REQUIRE(LargestDifference(fixture.Run(Gradient()), Gradient()) <= 1);

    fixture.Enable({{"Stencil", "Features.fx"}});
    const auto stencil = fixture.Run(gray);
    REQUIRE(stencil[10][0] == 0);
    REQUIRE(stencil[WIDTH - 10][0] == 100);

    fixture.Enable({{"History", "Features.fx"}});
    REQUIRE(fixture.Run(gray, 40)[0][0] == 40);
    REQUIRE(fixture.library->Timings().size() == 1);
    REQUIRE(fixture.library->Timings()[0].milliseconds > 0.0);
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Effect chain: every built-in effect gives a sane picture", "[vulkan]") {
    REQUIRE_GPU();
    for (const auto& file : fixture.library->Files()) {
        const auto name = PathToString(file.filename());
        fixture.Enable({{name.substr(0, name.find('.')), name}});
        const auto output = fixture.Run(Gradient(), 3);
        INFO(name << '\n' << fixture.library->Messages());
        REQUIRE(fixture.processed);
        if (name != "RL_DepthView.fx") {
            REQUIRE(LargestDifference(output, Gradient()) < 70);
        }
    }
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Effect chain: hands depth over reversed", "[vulkan]") {
    REQUIRE_GPU();
    fixture.AddFile("Raw.fx", std::string{HEADER} + R"(
float4 PS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ return tex2D(ReShade::DepthBuffer, uv).x; }
technique Raw { pass { VertexShader = PostProcessVS; PixelShader = PS; } })");
    fixture.Enable({{"Raw", "Raw.fx"}});

    // The game draws to the left half of its depth buffer. The other half has another value.
    const auto values = MakePicture([](u32 x, u32) {
        const float depth = x < WIDTH / 2 ? 0.25f : 0.9f;
        Color bytes;
        std::memcpy(bytes.data(), &depth, sizeof(depth));
        return bytes;
    });
    constexpr VkExtent2D extent{WIDTH, HEIGHT};
    vk::Image image = CreateWrappedImage(*gpu->allocator, extent, VK_FORMAT_R32_SFLOAT);
    const vk::ImageView view = CreateWrappedImageView(*gpu->device, image, VK_FORMAT_R32_SFLOAT);
    UploadImage(*gpu->device, *gpu->allocator, *gpu->scheduler, image, extent, VK_FORMAT_R32_SFLOAT,
                {values.data()->data(), values.size() * 4});
    SceneDepth depth{*image, *view, extent, {WIDTH / 2, HEIGHT}, {1.0f, 1.0f}, true};
    REQUIRE(fixture.Run(Gradient(), 1, &depth)[WIDTH - 3][0] == 64);
    depth.reversed = false;
    REQUIRE(fixture.Run(Gradient(), 1, &depth)[WIDTH - 3][0] == 191);
    // Depth that is gone must not linger.
    REQUIRE(fixture.Run(Gradient())[5][0] == 0);
    REQUIRE(validation_errors == 0);
}

namespace {

/// Stands in for a game's depth buffer.
struct GameDepth {
    GameDepth(Gpu& gpu_, SceneCapture& capture_, VkExtent2D extent_)
        : gpu{gpu_}, capture{capture_}, extent{extent_} {
        image = gpu.allocator->CreateImage({
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_D32_SFLOAT,
            .extent = {extent.width, extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        });
        buffer = CreateWrappedBuffer(*gpu.allocator, extent.width * extent.height * 4,
                                     MemoryUsage::Upload);
    }

    void Fill(float value) {
        gpu.scheduler->Finish();
        const auto bytes = buffer.Mapped();
        for (size_t i = 0; i + 4 <= bytes.size(); i += 4) {
            std::memcpy(bytes.data() + i, &value, 4);
        }
        buffer.Flush();
        gpu.scheduler->RequestOutsideRenderPassOperationContext();
        gpu.scheduler->Record([this](vk::CommandBuffer cmdbuf) {
            VkImageMemoryBarrier barrier{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .pNext = nullptr,
                .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = *image,
                .subresourceRange{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
            };
            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                   VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, barrier);
            const VkBufferImageCopy copy{
                .bufferOffset = 0,
                .bufferRowLength = 0,
                .bufferImageHeight = 0,
                .imageSubresource{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
                .imageOffset{},
                .imageExtent{extent.width, extent.height, 1},
            };
            cmdbuf.CopyBufferToImage(*buffer, *image, VK_IMAGE_LAYOUT_GENERAL, copy);
        });
    }

    void Clear() {
        capture.OnDepthClear(*image);
        Fill(1.0f);
    }

    /// Draws a scene whose every pixel has one depth.
    void Scene(float value, int draws, VkImage color = VK_NULL_HANDLE) {
        Clear();
        Fill(value);
        for (int i = 0; i < draws; ++i) {
            capture.OnDraw({
                .color = color,
                .depth = *image,
                .depth_format = VK_FORMAT_D32_SFLOAT,
                .depth_layers{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
                .extent = extent,
                .used_extent = extent,
                .direction = -1,
            });
        }
    }

    Gpu& gpu;
    SceneCapture& capture;
    VkExtent2D extent;
    vk::Image image;
    vk::Buffer buffer;
};

} // Anonymous namespace

TEST_CASE("Scene capture: finds the depth of the shown picture", "[vulkan]") {
    REQUIRE_GPU();
    fixture.AddFile("Raw.fx", std::string{HEADER} + R"(
float4 PS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ return 1 - tex2D(ReShade::DepthBuffer, uv).x; }
technique Raw { pass { VertexShader = PostProcessVS; PixelShader = PS; } })");
    fixture.Enable({{"Raw", "Raw.fx"}});

    constexpr VkExtent2D screen{WIDTH, HEIGHT};
    constexpr VkFormat format = VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    SceneCapture capture{*gpu->device, *gpu->allocator, *gpu->scheduler};
    GameDepth scene{*gpu, capture, {WIDTH / 2, HEIGHT / 2}};
    GameDepth shadow{*gpu, capture, {HEIGHT, HEIGHT}};
    const vk::Image targets[2]{CreateWrappedImage(*gpu->allocator, screen, format),
                               CreateWrappedImage(*gpu->allocator, screen, format)};
    const VkImage a = *targets[0];
    const VkImage b = *targets[1];
    const auto draw_ui = [&](VkImage target) {
        for (int i = 0; i < 4; ++i) {
            capture.OnDraw({.color = target, .extent = screen});
        }
    };
    // Shows a picture and returns the depth in it, 0 to 255, or -1 without depth.
    const auto show = [&](VkImage target) {
        capture.Request();
        const auto depth = capture.OnPresent(target, screen);
        return depth ? static_cast<int>(fixture.Run(Gradient(), 1, &*depth)[70][0]) : -1;
    };
    const auto close = [](int value, float depth) {
        return std::abs(value - static_cast<int>(depth * 255.0f)) <= 1;
    };

    // Nothing is known about the screen yet.
    REQUIRE(show(a) == -1);
    REQUIRE(show(b) == -1);

    SECTION("scene drawn aside, next picture already started") {
        shadow.Scene(0.9f, 50);
        scene.Scene(0.2f, 20);
        draw_ui(a);
        shadow.Scene(0.9f, 50);
        scene.Scene(0.4f, 20);
        REQUIRE(close(show(a), 0.2f));
        draw_ui(b);
        scene.Scene(0.6f, 20);
        REQUIRE(close(show(a), 0.2f));
        REQUIRE(close(show(b), 0.4f));
        draw_ui(a);
        REQUIRE(close(show(a), 0.6f));
        // A small preview, drawn while the interface is, does not replace the scene.
        scene.Scene(0.1f, 5);
        draw_ui(a);
        REQUIRE(close(show(a), 0.6f));
        // The next picture is a menu without a scene.
        draw_ui(b);
        REQUIRE(show(b) == -1);
    }
    SECTION("scene drawn straight to the screen") {
        scene.Scene(0.3f, 20, a);
        draw_ui(a);
        scene.Scene(0.5f, 20, b);
        REQUIRE(close(show(a), 0.3f));
        REQUIRE(close(show(b), 0.5f));
        scene.Scene(0.7f, 20, a);
        REQUIRE(close(show(b), 0.5f));
        REQUIRE(close(show(a), 0.7f));
    }
    SECTION("picture copied to the screen") {
        for (int i = 0; i < 10; ++i) {
            const float depth = 0.1f + 0.05f * static_cast<float>(i);
            scene.Scene(depth, 20);
            const int value = show(i % 2 ? b : a);
            if (i > 8) {
                REQUIRE(close(value, depth));
            }
        }
    }
    SECTION("nothing is kept when nobody asks") {
        for (int i = 0; i < 10; ++i) {
            capture.OnPresent(a, screen);
        }
        REQUIRE_FALSE(capture.IsActive());
    }
    gpu->scheduler->Finish();
    REQUIRE(validation_errors == 0);
}

namespace {

/// Stands in for a network of the driver and fills the output with one color.
template <typename Frame>
struct FakeNetwork final : NeuralNetwork<Frame> {
    struct Log {
        std::vector<Frame> frames;
        int releases{};
        bool fails{};
        VkClearColorValue color{.float32 = {1.0f, 0.0f, 0.0f, 1.0f}};
    };
    FakeNetwork(const vk::DeviceDispatch& dld_, Log& log_) : dld{dld_}, log{log_} {}

    bool Record(VkCommandBuffer cmdbuf, const Frame& frame) override {
        if (log.fails) {
            return false;
        }
        log.frames.push_back(frame);
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        dld.vkCmdClearColorImage(cmdbuf, frame.output.image, VK_IMAGE_LAYOUT_GENERAL, &log.color, 1,
                                 &range);
        return true;
    }
    void Release() override {
        ++log.releases;
    }
    std::string Error() const override {
        return log.fails ? "broken on purpose" : "";
    }

    const vk::DeviceDispatch& dld;
    Log& log;
};

} // Anonymous namespace

TEST_CASE("Effect chain: frees its memory when it stays switched off", "[vulkan]") {
    REQUIRE_GPU();
    fixture.AddFile("Half.fx", std::string{HEADER} + R"(
float4 HalfPS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ return tex2D(ReShade::BackBuffer, uv) * 0.5; }
technique Half { pass { VertexShader = PostProcessVS; PixelShader = HalfPS; } })");
    const auto gray = MakePicture([](u32, u32) { return Color{100, 100, 100, 255}; });
    using Network = FakeNetwork<ReconstructionFrame>;
    Network::Log log;
    fixture.chain->SetReconstructionBackend(
        std::make_unique<Network>(gpu->device->GetDispatchLoader(), log));
    fixture.Enable({{"Half", "Half.fx"}});
    REQUIRE(std::abs(fixture.Run(gray)[0][0] - 50) <= 1);
    const int releases = log.releases;

    // A short break keeps everything ready, and does not add up with the next one.
    for (int i = 0; i < 2; ++i) {
        fixture.library->SetEnabled(false);
        REQUIRE(fixture.Run(gray, EffectChain::FRAMES_UNTIL_RELEASE - 1) == gray);
        REQUIRE(log.releases == releases);
        fixture.library->SetEnabled(true);
        REQUIRE(std::abs(fixture.Run(gray)[0][0] - 50) <= 1);
    }
    fixture.library->SetEnabled(false);
    REQUIRE(fixture.Run(gray, EffectChain::FRAMES_UNTIL_RELEASE * 2) == gray);
    REQUIRE(log.releases == releases + 1);
    fixture.library->SetEnabled(true);
    REQUIRE(std::abs(fixture.Run(gray)[0][0] - 50) <= 1);
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Effect chain: leaves the interface of the game alone", "[vulkan]") {
    REQUIRE_GPU();
    // Looks at the neighbors as well, so an interface that it sees would leak.
    fixture.AddFile("Negative.fx", std::string{HEADER} + R"(
float4 PS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{ return 1 - 0.5 * (tex2D(ReShade::BackBuffer, uv - float2(4, 0) * ReShade::PixelSize) +
                    tex2D(ReShade::BackBuffer, uv + float2(4, 0) * ReShade::PixelSize)); }
technique Negative { pass { VertexShader = PostProcessVS; PixelShader = PS; } })");
    fixture.Enable({{"Negative", "Negative.fx"}});

    constexpr VkExtent2D screen{WIDTH, HEIGHT};
    constexpr VkFormat format = VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    HudCapture capture{*gpu->device, *gpu->allocator, *gpu->scheduler};
    const auto create_target = [&] {
        return gpu->allocator->CreateImage({
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = format,
            .extent = {WIDTH, HEIGHT, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                     VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        });
    };
    vk::Image targets[2]{create_target(), create_target()};
    const vk::ImageView views[2]{CreateWrappedImageView(*gpu->device, targets[0], format),
                                 CreateWrappedImageView(*gpu->device, targets[1], format)};
    const auto upload = [&](size_t index, const Picture& picture) {
        UploadImage(*gpu->device, *gpu->allocator, *gpu->scheduler, targets[index], screen, format,
                    {picture.data()->data(), picture.size() * 4});
    };
    constexpr Color GRAY{100, 100, 100, 255};
    constexpr Color HEART{255, 0, 0, 255};
    const Picture scene = MakePicture([&](u32, u32) { return GRAY; });
    const auto in_heart = [](u32 x, u32 y) { return x >= 40 && x < 56 && y >= 10 && y < 20; };
    const Picture with_hud =
        MakePicture([&](u32 x, u32 y) { return in_heart(x, y) ? HEART : GRAY; });
    const auto draw = [&](size_t index, bool blended, bool tests_depth = false) {
        return capture.BeforeDraw({*targets[index], screen, blended, tests_depth});
    };
    // Shows a picture and returns what the effect made of it.
    const auto show = [&](size_t index, const Picture& picture) {
        capture.Request();
        const HudPicture hud{*views[index], capture.OnPresent(*targets[index], screen, format)};
        return std::pair{hud.without != VK_NULL_HANDLE,
                         fixture.Run(picture, 1, nullptr, hud.without ? &hud : nullptr)};
    };
    const auto frame = [&](size_t index, const Picture& before, const Picture& after) {
        upload(index, before);
        draw(index, false);
        const bool copied = draw(index, true);
        upload(index, after);
        CHECK(!draw(index, true));
        CHECK(!draw(index, false));
        const auto [found, result] = show(index, after);
        CHECK(found == copied);
        return std::pair{found, result};
    };
    frame(0, scene, with_hud);
    frame(1, scene, with_hud);

    SECTION("a game with a single display image") {
        for (size_t i = 0; i < 4; ++i) {
            upload(0, scene);
            draw(0, false);
            // A copy of every picture, not only of the first one.
            CHECK(draw(0, true));
            CHECK(show(0, with_hud).first);
        }
        // The same picture once more
        CHECK(show(0, with_hud).first);
    }
    SECTION("a heart") {
        for (size_t i = 0; i < 4; ++i) {
            const auto [found, result] = frame(i % 2, scene, with_hud);
            REQUIRE(found);
            int worst_heart = 0;
            int worst_scene = 0;
            for (u32 y = 0; y < HEIGHT; ++y) {
                for (u32 x = 0; x < WIDTH; ++x) {
                    const auto& color = result[y * WIDTH + x];
                    const bool close = x >= 39 && x < 57 && y >= 9 && y < 21;
                    for (int c = 0; c < 3; ++c) {
                        if (in_heart(x, y)) {
                            worst_heart = (std::max)(worst_heart, std::abs(color[c] - HEART[c]));
                        } else if (!close) {
                            worst_scene = (std::max)(worst_scene, std::abs(color[c] - 155));
                        }
                    }
                }
            }
            CHECK(worst_heart == 0);
            CHECK(worst_scene <= 1);
        }
    }
    SECTION("a fade over everything is not an interface") {
        const Picture faded = MakePicture([](u32, u32) { return Color{50, 50, 50, 255}; });
        const auto [found, result] = frame(0, scene, faded);
        REQUIRE(found);
        CHECK(std::abs(result[0][0] - 205) <= 1);
        CHECK(std::abs(result[WIDTH * HEIGHT / 2][1] - 205) <= 1);
    }
    SECTION("the scene is drawn straight to the screen") {
        draw(0, false, true);
        CHECK(!draw(0, true, true));
        CHECK(draw(0, true));         // Rain
        CHECK(!draw(0, false, true)); // More of the scene
        CHECK(draw(0, true));         // Hearts
        CHECK(!draw(0, true));
        CHECK(show(0, scene).first);
    }
    SECTION("a picture without an interface") {
        draw(0, false);
        draw(0, false);
        CHECK(!show(0, scene).first);
    }
    SECTION("switched off") {
        for (int i = 0; i < 10; ++i) {
            capture.OnPresent(*targets[0], screen, format);
        }
        CHECK(!capture.IsActive());
        CHECK(fixture.chain->UsesHud());
        fixture.library->SetKeepHud(false);
        CHECK(!fixture.chain->UsesHud());
        CHECK(!Preset::Parse(fixture.library->GetPreset().Serialize()).keep_hud);
    }
    gpu->scheduler->Finish();
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Effect chain: DLSS 5 adds what the network changed", "[vulkan]") {
    REQUIRE_GPU();
    FakeNetwork<NeuralFrame>::Log log;
    const TechniqueId id{"RL_DLSS5", "RL_DLSS5.fx"};
    fixture.chain->SetNeuralBackend(
        std::make_unique<FakeNetwork<NeuralFrame>>(gpu->device->GetDispatchLoader(), log));
    fixture.library->SetValue(id.file, "Strength", {0.5});
    fixture.library->SetValue(id.file, "Detail", {0.25});
    fixture.Enable({id});
    const auto gray = MakePicture([](u32, u32) { return Color{100, 100, 100, 255}; });
    const auto output = fixture.Run(gray, 2);
    INFO(fixture.library->Messages());
    REQUIRE(std::abs(output[500][0] - 178) <= 1);
    REQUIRE(std::abs(output[500][1] - 50) <= 1);
    REQUIRE(log.frames.size() == 2);
    REQUIRE(log.frames[0].extent.width == WIDTH);
    REQUIRE(log.frames[0].extent.height == HEIGHT);
    REQUIRE(log.frames[0].model == 2);
    REQUIRE(log.frames[0].structure == 0.25f);
    REQUIRE(log.frames[1].reset);
    REQUIRE(fixture.chain->UsesDepth());

    // Another model needs a new start, but only once.
    fixture.library->SetValue(id.file, "Model", {0.0});
    fixture.Run(gray, 2);
    REQUIRE(log.releases == 1);
    REQUIRE(log.frames[2].model == 1);
    REQUIRE(log.frames[2].reset);

    // The picture survives a network that stops working.
    log.fails = true;
    REQUIRE(LargestDifference(fixture.Run(Gradient(), 2), Gradient()) <= 1);
    REQUIRE(fixture.library->Messages().find("broken on purpose") != std::string::npos);
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Effect chain: DLSS 5 leaves outlines clean", "[vulkan]") {
    REQUIRE_GPU();
    FakeNetwork<NeuralFrame>::Log log;
    log.color = {.float32 = {0.5f, 0.5f, 0.5f, 1.0f}};
    const TechniqueId id{"RL_DLSS5", "RL_DLSS5.fx"};
    fixture.chain->SetNeuralBackend(
        std::make_unique<FakeNetwork<NeuralFrame>>(gpu->device->GetDispatchLoader(), log));
    fixture.library->SetValue(id.file, "Strength", {1.0});
    fixture.Enable({id});
    // The network works at 720 lines and makes everything gray. What is left of a sharp outline
    // is what its coarser picture could not follow.
    fixture.extent = {1920, 1080};
    Picture input;
    for (u32 y = 0; y < fixture.extent.height; ++y) {
        for (u32 x = 0; x < fixture.extent.width; ++x) {
            const u8 value = x + y / 4 < 1000 ? 60 : 200;
            input.push_back({value, value, value, 255});
        }
    }
    const auto output = fixture.Run(input, 1);
    INFO(fixture.library->Messages());
    REQUIRE(log.frames.size() == 1);
    REQUIRE(log.frames[0].extent.height == 720);
    double sum = 0.0;
    for (const auto& pixel : output) {
        sum += (std::max)(std::abs(pixel[0] - 128) - 1, 0); // Not what rounding does
    }
    const double halo = sum / fixture.extent.height;
    CAPTURE(halo);
    CHECK(halo < 30.0);
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Effect chain: DLSS 5 without the library changes nothing", "[vulkan]") {
    REQUIRE_GPU();
    fixture.Enable({{"RL_DLSS5", "RL_DLSS5.fx"}});
    REQUIRE(LargestDifference(fixture.Run(Gradient(), 2), Gradient()) <= 1);
    REQUIRE(fixture.library->Messages().find("DLSS 5") != std::string::npos);
    REQUIRE(validation_errors == 0);
}

namespace {

struct TestCamera {
    double x{}, y{}, z{}, yaw{};

    /// By rows, looking along negative z, with a depth range from -1 to 1.
    Matrix WorldToClip(double aspect) const {
        const double c = std::cos(yaw), s = std::sin(yaw);
        const Matrix view{c, 0, -s, -(c * x - s * z), 0, 1, 0, -y,
                          s, 0, c,  -(s * x + c * z), 0, 0, 0, 1};
        const Matrix projection{1.2, 0,        0,         0, 0, 1.2 * aspect, 0, 0, 0,
                                0,   -1.00001, -0.200001, 0, 0, -1,           0};
        return Multiply(projection, view);
    }
};

std::array<double, 3> Project(const Matrix& m, const std::array<double, 3>& p) {
    std::array<double, 4> r{};
    for (size_t i = 0; i < 4; ++i) {
        r[i] = m[i * 4] * p[0] + m[i * 4 + 1] * p[1] + m[i * 4 + 2] * p[2] + m[i * 4 + 3];
    }
    return {r[0] / r[3], r[1] / r[3], r[2] / r[3]};
}

} // Anonymous namespace

TEST_CASE("Scene camera: found among objects and old cameras", "[video_core]") {
    constexpr double aspect = 16.0 / 9.0;
    constexpr VkExtent2D extent{1920, 1080};
    const CameraFinder::View view{
        .viewport{0.0f, 1080.0f, 1920.0f, -1080.0f, 0.0f, 1.0f},
        .extent = extent,
        .minus_one_to_one = true,
    };
    std::map<GPUVAddr, std::vector<float>> memory;
    const auto read = [&](GPUVAddr address, std::span<float> output) {
        for (const auto& [start, data] : memory) {
            if (address >= start && address + output.size_bytes() <= start + data.size() * 4) {
                std::memcpy(output.data(), data.data() + (address - start) / 4,
                            output.size_bytes());
                return true;
            }
        }
        return false;
    };
    const auto store = [&](GPUVAddr address, size_t offset, const Matrix& matrix, bool columns) {
        auto& data = memory[address];
        data.resize(256);
        for (size_t i = 0; i < 16; ++i) {
            data[offset / 4 + i] = static_cast<float>(matrix[columns ? (i % 4) * 4 + i / 4 : i]);
        }
    };
    const bool columns = GENERATE(false, true);
    std::vector<Matrix> history;
    SceneCamera last{};
    for (int frame = 0; frame < 4; ++frame) {
        const TestCamera camera{100.0 + frame * 0.1, 20.0, -300.0, 0.4 + frame * 0.01};
        const TestCamera old{100.0 + (frame - 1) * 0.1, 20.0, -300.0, 0.4 + (frame - 1) * 0.01};
        // The old camera comes first in memory.
        store(0x1000, 64, old.WorldToClip(aspect), columns);
        store(0x1000, 256, camera.WorldToClip(aspect), columns);
        CameraFinder finder;
        for (int draw = 0; draw < 10; ++draw) {
            // Every object has a matrix with the shape of a camera, all in the same place.
            const TestCamera object{draw * 3.0, 1.0, frame * 2.0, draw * 0.3};
            store(0x9000, 0, object.WorldToClip(aspect), columns);
            const std::array<CameraFinder::Constants, 2> constants{{{0x9000, 512}, {0x1000, 1024}}};
            finder.OnDraw(constants, view, read);
        }
        const auto found = finder.Find(history);
        REQUIRE(found);
        const SceneCamera result = MakeSceneCamera(*found, extent);
        const auto expected = Project(camera.WorldToClip(aspect), {90.0, 25.0, -340.0});
        const auto screen = Project(result.world_to_screen, {90.0, 25.0, -340.0});
        // On the first picture nobody can tell the old camera apart.
        if (frame > 0) {
            REQUIRE(std::abs(screen[0] - (expected[0] * 0.5 + 0.5)) < 1e-4);
            REQUIRE(std::abs(screen[1] - (0.5 - expected[1] * 0.5)) < 1e-4);
            REQUIRE(std::abs(screen[2] - (expected[2] * 0.5 + 0.5)) < 1e-4);
        }
        if (frame > 1) {
            const auto moved = Project(*result.ScreenTo(last), screen);
            const auto before = Project(last.world_to_screen, {90.0, 25.0, -340.0});
            REQUIRE(std::abs(moved[0] - before[0]) < 1e-4);
            REQUIRE(std::abs(moved[1] - before[1]) < 1e-4);
        }
        last = result;
        RememberCamera(history, *found);
        // The depth buffer may be cleared and used again in the same picture.
        const auto again = finder.Find(history);
        REQUIRE(again->world_to_clip == found->world_to_clip);
    }
}

TEST_CASE("Scene camera: ignores other numbers", "[video_core]") {
    constexpr float aspect = 16.0f / 9.0f;
    const auto match = [&](const Matrix& matrix) {
        std::array<float, 16> values;
        std::ranges::transform(matrix, values.begin(),
                               [](double value) { return static_cast<float>(value); });
        return MatchCamera(values, aspect).has_value();
    };
    const Matrix camera = TestCamera{1, 2, 3, 0.5}.WorldToClip(aspect);
    REQUIRE(match(camera));
    REQUIRE(!match(TestCamera{1, 2, 3, 0.5}.WorldToClip(1.0))); // A shadow or a reflection
    REQUIRE(!match(TestCamera{}.WorldToClip(aspect)));          // Only a projection
    REQUIRE(!match({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}));
    REQUIRE(!match({}));
    std::minstd_rand random;
    int found = 0;
    for (int i = 0; i < 200000; ++i) {
        Matrix matrix;
        for (auto& value : matrix) {
            value = static_cast<int>(random() % 2001 - 1000) / 1000.0;
        }
        found += match(matrix);
    }
    REQUIRE(found == 0);
}

TEST_CASE("Effect chain: DLSS 5 gets the movement of the camera", "[vulkan]") {
    REQUIRE_GPU();
    // Shows the motion that the network gets, 128 is no movement.
    fixture.AddFile("Motion.fx", std::string{HEADER} + R"(
uniform float4x4 Reprojection < source = "rl_reprojection"; >;
uniform bool HasCamera < source = "rl_has_camera"; >;
float4 PS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
    const float depth = tex2D(ReShade::DepthBuffer, uv).x;
    const float4 previous = mul(Reprojection, float4(uv, depth, 1));
    return float4((previous.xy / previous.w - uv) * 5.0 + 128.0 / 255.0, HasCamera, 1);
}
technique Motion { pass { VertexShader = PostProcessVS; PixelShader = PS; } })");
    fixture.Enable({{"Motion", "Motion.fx"}});
    constexpr VkExtent2D extent{WIDTH, HEIGHT};
    constexpr double aspect = 2.0;
    const CameraFinder::View view{
        .viewport{0, HEIGHT, WIDTH, -static_cast<float>(HEIGHT), 0, 1},
        .extent = extent,
        .minus_one_to_one = true,
    };
    const TestCamera now{10.0, 5.0, 3.0, 0.3};
    const TestCamera before{10.2, 5.1, 2.9, 0.27};
    const auto camera = MakeSceneCamera({now.WorldToClip(aspect), view}, extent);
    const auto previous = MakeSceneCamera({before.WorldToClip(aspect), view}, extent);

    // The same depth everywhere. The expected movement of the point at pixel 100, 20 follows.
    const float value = 0.99f;
    Picture values(WIDTH * HEIGHT);
    for (auto& bytes : values) {
        std::memcpy(bytes.data(), &value, sizeof(value));
    }
    vk::Image image = CreateWrappedImage(*gpu->allocator, extent, VK_FORMAT_R32_SFLOAT);
    const vk::ImageView image_view =
        CreateWrappedImageView(*gpu->device, image, VK_FORMAT_R32_SFLOAT);
    UploadImage(*gpu->device, *gpu->allocator, *gpu->scheduler, image, extent, VK_FORMAT_R32_SFLOAT,
                {values.data()->data(), values.size() * 4});
    SceneDepth depth{*image, *image_view, extent,   extent, {1.0f, 1.0f},
                     false,  camera,      previous, false};
    const std::array<double, 3> screen{100.5 / WIDTH, 20.5 / HEIGHT, value};
    const auto world = Project(*Invert(camera.world_to_screen), screen);
    const auto old = Project(previous.world_to_screen, world);
    const auto output = fixture.Run(Gradient(), 1, &depth)[20 * WIDTH + 100];
    INFO(fixture.library->Messages());
    REQUIRE(std::abs(old[0] - screen[0]) > 0.005);
    REQUIRE(std::abs(output[0] - (128 + (old[0] - screen[0]) * 5 * 255)) <= 1.5);
    REQUIRE(std::abs(output[1] - (128 + (old[1] - screen[1]) * 5 * 255)) <= 1.5);
    REQUIRE(output[2] == 255);
    depth.repeated = true;
    REQUIRE(std::abs(fixture.Run(Gradient(), 1, &depth)[20 * WIDTH + 100][0] - 128) <= 1);
    depth.camera.reset();
    REQUIRE(fixture.Run(Gradient(), 1, &depth)[20 * WIDTH + 100][2] == 0);

    // Only with a camera may the network use earlier pictures.
    FakeNetwork<NeuralFrame>::Log log;
    fixture.chain->SetNeuralBackend(
        std::make_unique<FakeNetwork<NeuralFrame>>(gpu->device->GetDispatchLoader(), log));
    fixture.Enable({{"RL_DLSS5", "RL_DLSS5.fx"}});
    fixture.Run(Gradient(), 1, &depth);
    depth.camera = camera;
    fixture.Run(Gradient(), 2, &depth);
    REQUIRE(log.frames.size() == 3);
    REQUIRE(log.frames[0].reset);
    REQUIRE(log.frames[1].reset);
    REQUIRE(!log.frames[2].reset);
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Effect chain: DLSS 5 for every second picture", "[vulkan]") {
    REQUIRE_GPU();
    // Shows which way the network's last picture lies, 128 is no movement.
    fixture.AddFile("Motion.fx", std::string{HEADER} + R"(
uniform float4x4 Reprojection < source = "rl_neural_reprojection"; >;
float4 PS(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target
{
    const float4 previous = mul(Reprojection, float4(uv, tex2D(ReShade::DepthBuffer, uv).x, 1));
    return float4((previous.xy / previous.w - uv) * 5.0 + 128.0 / 255.0, 0, 1);
}
technique Motion { pass { VertexShader = PostProcessVS; PixelShader = PS; } })");
    FakeNetwork<NeuralFrame>::Log log;
    const TechniqueId id{"RL_DLSS5", "RL_DLSS5.fx"};
    const TechniqueId motion{"Motion", "Motion.fx"};
    fixture.chain->SetNeuralBackend(
        std::make_unique<FakeNetwork<NeuralFrame>>(gpu->device->GetDispatchLoader(), log));
    fixture.library->SetValue(id.file, "Strength", {0.5});
    fixture.library->SetValue(id.file, "Every", {1.0});
    fixture.Enable({id});

    constexpr VkExtent2D extent{WIDTH, HEIGHT};
    const CameraFinder::View view{
        .viewport{0, HEIGHT, WIDTH, -static_cast<float>(HEIGHT), 0, 1},
        .extent = extent,
        .minus_one_to_one = true,
    };
    const float value = 0.99f;
    const std::vector<float> values(WIDTH * HEIGHT, value);
    vk::Image image = CreateWrappedImage(*gpu->allocator, extent, VK_FORMAT_R32_SFLOAT);
    const vk::ImageView image_view =
        CreateWrappedImageView(*gpu->device, image, VK_FORMAT_R32_SFLOAT);
    UploadImage(*gpu->device, *gpu->allocator, *gpu->scheduler, image, extent, VK_FORMAT_R32_SFLOAT,
                {reinterpret_cast<const u8*>(values.data()), values.size() * 4});
    SceneDepth depth{*image, *image_view, extent, extent, {1.0f, 1.0f},
                     false,  {},          {},     false};
    const auto camera = [&](int picture) {
        return MakeSceneCamera(
            {TestCamera{10.0 + picture * 0.1, 5.0, 3.0, 0.3 + picture * 0.01}.WorldToClip(2.0),
             view},
            extent);
    };
    const auto gray = MakePicture([](u32, u32) { return Color{100, 100, 100, 255}; });
    const auto run = [&](int picture) {
        depth.camera = camera(picture);
        depth.previous_camera = camera(picture - 1);
        return fixture.Run(gray, 1, &depth);
    };
    // Without a camera nothing can be moved along.
    fixture.Run(gray, 3, &depth);
    REQUIRE(log.frames.size() == 3);

    const auto full = run(0);
    INFO(fixture.library->Messages());
    REQUIRE(log.frames.size() == 4);
    for (int i = 1; i < 7; ++i) {
        const auto output = run(i);
        CHECK(log.frames.size() == static_cast<size_t>(4 + i / 2));
        CHECK(LargestDifference({output[20 * WIDTH + 64]}, {full[20 * WIDTH + 64]}) <= 1);
    }
    REQUIRE(std::abs(full[500][0] - 178) <= 1);
    CHECK(!log.frames.back().reset);

    fixture.Enable({id, motion});
    run(6);
    for (int i = 7; i < 11; ++i) {
        const size_t before = log.frames.size();
        const auto output = run(i)[20 * WIDTH + 100];
        const int age = log.frames.size() == before ? 1 : 2;
        CAPTURE(i, age);
        const std::array<double, 3> screen{100.5 / WIDTH, 20.5 / HEIGHT, value};
        const auto world = Project(*Invert(camera(i).world_to_screen), screen);
        const auto old = Project(camera(i - age).world_to_screen, world);
        CHECK(std::abs(output[0] - (128 + (old[0] - screen[0]) * 5 * 255)) <= 1.5);
        CHECK(std::abs(output[1] - (128 + (old[1] - screen[1]) * 5 * 255)) <= 1.5);
    }

    // A network that stops working must not leave its last picture behind.
    fixture.Enable({id});
    run(11);
    log.fails = true;
    CHECK(LargestDifference(run(12), gray) + LargestDifference(run(13), gray) <= 160);
    CHECK(LargestDifference(run(14), gray) <= 1);
    CHECK(LargestDifference(run(15), gray) <= 1);
    REQUIRE(validation_errors == 0);
}

namespace {

constexpr double SCENE_ASPECT = 2.0;
constexpr TestCamera SCENE_CAMERA{5000.0, 2.0, 4000.0, 0.0};

SceneCamera MakeTestScene(VkExtent2D extent, const TestCamera& eye = SCENE_CAMERA) {
    const CameraFinder::View view{
        .viewport{0, static_cast<float>(extent.height), static_cast<float>(extent.width),
                  -static_cast<float>(extent.height), 0, 1},
        .extent = extent,
        .minus_one_to_one = true,
    };
    return MakeSceneCamera({eye.WorldToClip(SCENE_ASPECT), view}, extent);
}

/// White ground and, ten meters ahead, a red wall that is five meters high. Drawn by a vertex
/// shader that was changed to hand over its triangles.
struct TriangleScene {
    explicit TriangleScene(Fixture& fixture) : gpu{fixture.gpu} {
        const auto& logical = gpu.device->GetLogical();
        const auto matrix = SCENE_CAMERA.WorldToClip(SCENE_ASPECT);
        std::string text = "static const float4 ROWS[4] = {";
        for (size_t row = 0; row < 4; ++row) {
            text += fmt::format("{}float4({:.9f}, {:.9f}, {:.9f}, {:.9f})", row ? ", " : "",
                                matrix[row * 4], matrix[row * 4 + 1], matrix[row * 4 + 2],
                                matrix[row * 4 + 3]);
        }
        text += R"(};
void SceneVS(uint id : SV_VertexID, out float4 position : SV_Position)
{
    const uint corner = id % 6;
    const float2 at = float2(corner == 1 || corner == 2 || corner == 4 ? 1 : 0,
                             corner == 2 || corner >= 4 ? 1 : 0);
    float4 world = id < 6 ? float4(4950 + at.x * 100, 0, 3970 + at.y * 50, 1)
                          : float4(4950 + at.x * 100, at.y * 5, 3990, 1);
    if (id >= 12)
    {
        // As many small triangles as wanted, deep below the ground
        const uint n = id / 3;
        const float3 place = frac(n * float3(0.7548777, 0.5698403, 0.3819660));
        world = float4(4950 + place.x * 100, -40 + place.y * 20, 3970 + place.z * 50, 1);
        world.xyz += float3(corner == 1, corner == 2, corner == 4) * 0.3;
    }
    position = float4(dot(ROWS[0], world), dot(ROWS[1], world), dot(ROWS[2], world),
                      dot(ROWS[3], world));
    position.y = -position.y; // Effects are drawn upside down
}
float4 PS() : SV_Target { return 0; }
technique T { pass { VertexShader = SceneVS; PixelShader = PS; } })";
        const auto path = fixture.root / "scene.fx";
        std::ofstream{path} << text;
        const auto effect = CompileEffect(path, {});
        INFO(effect->messages);
        REQUIRE(effect->valid);
        const auto entry = std::ranges::find_if(
            effect->spirv, [](const auto& item) { return item.first.ends_with("SceneVS"); });
        REQUIRE(entry != effect->spirv.end());
        const auto& [name, original] = *entry;
        const auto patched = CapturePositions(original);
        REQUIRE(patched.size() > original.size());
        // A shader that already does this is left alone.
        REQUIRE(CapturePositions(patched).empty());
        shader = CreateWrappedShaderModule(*gpu.device, patched);

        layout = logical.CreatePipelineLayout({
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        });
        const VkSubpassDescription subpass{.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS};
        render_pass = logical.CreateRenderPass({
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
            .subpassCount = 1,
            .pSubpasses = &subpass,
        });
        framebuffer = logical.CreateFramebuffer({
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = *render_pass,
            .width = WIDTH,
            .height = HEIGHT,
            .layers = 1,
        });
        const VkPipelineShaderStageCreateInfo stage{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = *shader,
            .pName = name.c_str(),
        };
        const VkPipelineVertexInputStateCreateInfo vertex_input{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        };
        const VkPipelineInputAssemblyStateCreateInfo input_assembly{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        };
        static constexpr std::array states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = static_cast<u32>(states.size()),
            .pDynamicStates = states.data(),
        };
        const VkPipelineRasterizationStateCreateInfo rasterization{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .rasterizerDiscardEnable = VK_TRUE,
            .lineWidth = 1.0f,
        };
        pipeline = logical.CreateGraphicsPipeline({
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .stageCount = 1,
            .pStages = &stage,
            .pVertexInputState = &vertex_input,
            .pInputAssemblyState = &input_assembly,
            .pRasterizationState = &rasterization,
            .pDynamicState = &dynamic,
            .layout = *layout,
            .renderPass = *render_pass,
        });
    }

    static constexpr u32 NUM_TRIANGLES = 4;

    void Draw(const SceneGeometry::Range& range, u32 num_triangles = NUM_TRIANGLES) {
        gpu.scheduler->RequestOutsideRenderPassOperationContext();
        gpu.scheduler->Record([this, range, num_triangles](vk::CommandBuffer cmdbuf) {
            BeginRenderPass(cmdbuf, *render_pass, *framebuffer, {WIDTH, HEIGHT});
            if (range.queries) {
                cmdbuf.WriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, range.queries,
                                      range.first_query);
            }
            cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, *pipeline);
            cmdbuf.BindTransformFeedbackBuffersEXT(0, 1, &range.buffer, &range.offset, &range.size);
            cmdbuf.BeginTransformFeedbackEXT(0, 0, nullptr, nullptr);
            cmdbuf.Draw(num_triangles * 3, 1, 0, 0);
            cmdbuf.EndTransformFeedbackEXT(0, 0, nullptr, nullptr);
            if (range.queries) {
                cmdbuf.WriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, range.queries,
                                      range.first_query + 1);
            }
            cmdbuf.EndRenderPass();
        });
        gpu.scheduler->InvalidateState();
    }

    /// What the game would have in its depth buffer and on the screen.
    static float DepthAt(const SceneCamera& camera, const TestCamera& place, VkExtent2D extent,
                         u32 x, u32 y, bool& wall) {
        const std::array<double, 3> screen{(x + 0.5) / extent.width, (y + 0.5) / extent.height,
                                           0.99};
        const auto far_point = Project(*Invert(camera.world_to_screen), screen);
        const std::array eye{place.x, place.y, place.z};
        const auto point = [&](double t) {
            return std::array{eye[0] + (far_point[0] - eye[0]) * t,
                              eye[1] + (far_point[1] - eye[1]) * t,
                              eye[2] + (far_point[2] - eye[2]) * t};
        };
        const auto at_wall = point((3990.0 - eye[2]) / (far_point[2] - eye[2]));
        if (at_wall[1] >= 0.0 && at_wall[1] <= 5.0) {
            wall = true;
            return static_cast<float>(Project(camera.world_to_screen, at_wall)[2]);
        }
        if (at_wall[1] > 5.0) {
            return 1.0f;
        }
        return static_cast<float>(
            Project(camera.world_to_screen, point(-eye[1] / (far_point[1] - eye[1])))[2]);
    }

    Gpu& gpu;
    vk::ShaderModule shader;
    vk::PipelineLayout layout;
    vk::RenderPass render_pass;
    vk::Framebuffer framebuffer;
    vk::Pipeline pipeline;
};

/// The scene with everything that ray tracing needs.
struct RayScene {
    /// Shared triangles were collected for a picture from another place.
    explicit RayScene(Fixture& fixture, bool masked = false, bool shared = false)
        : scene{fixture}, place{shared ? TestCamera{5000.7, 2.4, 4001.5, 0.05} : SCENE_CAMERA},
          camera{MakeTestScene(fixture.extent, place)},
          geometry{*fixture.gpu.device, *fixture.gpu.allocator, *fixture.gpu.scheduler, 64} {
        const VkExtent2D extent = fixture.extent;
        Gpu& gpu = fixture.gpu;
        REQUIRE(!geometry.HasTriangles());
        REQUIRE(!geometry.Reserve(65, false));
        // More room than the draw needs, and a draw that never comes, must not matter.
        const auto range = geometry.Reserve(TriangleScene::NUM_TRIANGLES + 7, masked);
        REQUIRE(range);
        // Mesa's software driver loses triangles that come after ones without numbers.
        if (!masked || gpu.device->GetDriverID() != VK_DRIVER_ID_MESA_LLVMPIPE) {
            REQUIRE(geometry.Reserve(20, !masked));
        }
        scene.Draw(*range);
        if (masked) {
            // Half of the rays pass through things with holes. Drawn often enough, few do.
            for (int i = 0; i < 2; ++i) {
                const auto more = geometry.Reserve(TriangleScene::NUM_TRIANGLES, masked);
                REQUIRE(more);
                scene.Draw(*more);
            }
        }
        if (shared) {
            geometry.Share(camera, 5);
            REQUIRE(!geometry.Find(5));
            geometry.Build(MakeTestScene(extent), 6);
            geometry.Reset();
            geometry.Share(camera, 7);
            REQUIRE(geometry.Find(6));
            REQUIRE(geometry.LastBuild() == 6);
        } else {
            geometry.Build(camera, 7);
            geometry.Reset();
            REQUIRE(!geometry.Find(6));
        }
        REQUIRE(!geometry.HasTriangles());
        REQUIRE(geometry.Find(7));

        std::vector<float> values;
        for (u32 y = 0; y < extent.height; ++y) {
            for (u32 x = 0; x < extent.width; ++x) {
                bool wall = false;
                values.push_back(TriangleScene::DepthAt(camera, place, extent, x, y, wall));
                input.push_back(wall                   ? Color{230, 20, 20, 255}
                                : values.back() < 1.0f ? Color{150, 150, 150, 255}
                                                       : Color{80, 80, 80, 255});
                if (wall) {
                    foot = y;
                }
            }
        }
        image = CreateWrappedImage(*gpu.allocator, extent, VK_FORMAT_R32_SFLOAT);
        view = CreateWrappedImageView(*gpu.device, image, VK_FORMAT_R32_SFLOAT);
        UploadImage(*gpu.device, *gpu.allocator, *gpu.scheduler, image, extent,
                    VK_FORMAT_R32_SFLOAT,
                    {reinterpret_cast<const u8*>(values.data()), values.size() * 4});
        depth = {*image, *view,  extent, extent, {1.0f, 1.0f},
                 false,  camera, camera, true,   geometry.Find(7)};
    }

    TriangleScene scene;
    TestCamera place;
    SceneCamera camera;
    SceneGeometry geometry;
    Picture input;
    u32 foot{}; ///< The last row with a wall
    vk::Image image;
    vk::ImageView view;
    SceneDepth depth{};
};

} // Anonymous namespace

#define REQUIRE_RAYS()                                                                             \
    REQUIRE_GPU();                                                                                 \
    if (!gpu->device->IsRayTracingSupported()) {                                                   \
        SKIP("no ray tracing");                                                                    \
    }

TEST_CASE("Ray tracing: light in a small scene", "[vulkan]") {
    REQUIRE_RAYS();
    const auto [masked, shared] =
        GENERATE(std::pair{false, false}, std::pair{true, false}, std::pair{false, true});
    CAPTURE(masked, shared);
    RayScene scene{fixture, masked, shared};
    const auto& [input, foot, depth] = std::tie(scene.input, scene.foot, scene.depth);

    const TechniqueId id{"RL_RayTracing", "RL_RayTracing.fx"};
    fixture.library->SetValue(id.file, "Rays", {4.0});
    fixture.Enable({id});
    const auto average = [&](const Picture& picture, u32 y, int c) {
        int sum = 0;
        for (u32 x = 32; x < 96; ++x) {
            sum += picture[y * WIDTH + x][c];
        }
        return sum / 64;
    };
    {
        fixture.library->SetValue(id.file, "Show", {2.0});
        const auto surfaces = fixture.Run(input, 1, &depth);
        INFO(fixture.library->Messages());
        // Up, towards the camera, and nothing in the sky.
        CHECK(std::abs(surfaces[(foot + 6) * WIDTH + 64][1] - 255) <= 2);
        CHECK(std::abs(surfaces[(foot + 6) * WIDTH + 64][2] - 128) <= 2);
        CHECK(std::abs(surfaces[(foot - 5) * WIDTH + 64][2] - 255) <= 2);
        CHECK(std::abs(surfaces[64][2] - 128) <= 2);
    }

    const u32 near_wall = foot + 1;
    const u32 far_away = HEIGHT - 2;
    const auto run = [&](double shade, double light) {
        fixture.library->SetValue(id.file, "Show", {0.0});
        fixture.library->SetValue(id.file, "Size", {4.0});
        fixture.library->SetValue(id.file, "Shade", {shade});
        fixture.library->SetValue(id.file, "Light", {light});
        const auto output = fixture.Run(input, 24, &depth);
        CHECK(output[5] == input[5]);
        // The noise is gone.
        int largest = 0;
        for (u32 x = 32; x < 96; ++x) {
            largest = (std::max)(largest, std::abs(output[near_wall * WIDTH + x][1] -
                                                   average(output, near_wall, 1)));
        }
        CHECK(largest <= 12);
        return output;
    };
    {
        INFO("Corners get darker");
        const auto output = run(1.0, 0.0);
        CAPTURE(average(output, near_wall, 1), average(output, far_away, 1));
        CHECK(average(output, near_wall, 1) < 130);
        CHECK(average(output, near_wall, 0) == average(output, near_wall, 1));
        CHECK(average(output, far_away, 1) > average(output, near_wall, 1) + 10);
    }
    {
        INFO("The wall throws red light on the ground");
        const auto output = run(0.0, 1.0);
        CAPTURE(average(output, near_wall, 0), average(output, near_wall, 1));
        CHECK(average(output, near_wall, 0) > average(output, near_wall, 1) + 8);
        CHECK(average(output, near_wall, 1) >= 150);
    }

    // Without triangles, for example in a menu, the picture stays as it is.
    scene.depth.triangles.reset();
    CHECK(LargestDifference(fixture.Run(input, 40, &depth), input) <= 1);
    gpu->scheduler->Finish();
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Ray tracing: Ray Reconstruction cleans the light", "[vulkan]") {
    REQUIRE_RAYS();
    const RayScene scene{fixture};
    const TechniqueId id{"RL_RayTracing", "RL_RayTracing.fx"};
    fixture.library->SetValue(id.file, "Shade", {1.0});
    fixture.Enable({id});
    const auto own = fixture.Run(scene.input, 24, &scene.depth);

    using Network = FakeNetwork<ReconstructionFrame>;
    Network::Log log;
    log.color = {.float32 = {0.5f, 0.0f, 0.0f, 0.25f}};
    fixture.chain->SetReconstructionBackend(
        std::make_unique<Network>(gpu->device->GetDispatchLoader(), log));
    fixture.Run(scene.input, 1, &scene.depth);
    REQUIRE(log.frames.empty());

    // It says that there is a lot of red light, and that only a quarter of the sky is seen. The
    // second does not count, because networks leave noise in it.
    fixture.library->SetValue(id.file, "Cleaner", {1.0});
    const auto output = fixture.Run(scene.input, 3, &scene.depth);
    INFO(fixture.library->Messages());
    const size_t ground = (HEIGHT - 4) * WIDTH + 64;
    CAPTURE(output[ground], own[ground]);
    CHECK(output[ground][0] > own[ground][0] + 8);
    CHECK(std::abs(output[ground][1] - own[ground][1]) <= 12);
    REQUIRE(log.frames.size() == 3);
    CHECK(log.frames[0].reset);
    CHECK(!log.frames[2].reset);
    CHECK(log.frames[0].extent.width == WIDTH / 2);
    CHECK(log.frames[2].milliseconds > 0.0f);

    // A picture without triangles breaks the line.
    SceneDepth menu = scene.depth;
    menu.triangles.reset();
    CHECK(LargestDifference(fixture.Run(scene.input, 1, &menu), scene.input) <= 1);
    REQUIRE(log.frames.size() == 3);
    fixture.Run(scene.input, 1, &scene.depth);
    REQUIRE(log.frames.size() == 4);
    CHECK(log.frames[3].reset);

    // When it stops working, or is switched off, the effect cleans the light itself.
    log.fails = true;
    CHECK(LargestDifference(fixture.Run(scene.input, 24, &scene.depth), own) <= 12);
    CHECK(fixture.library->Messages().find("broken on purpose") != std::string::npos);
    log.fails = false;
    const int releases = log.releases;
    fixture.library->SetValue(id.file, "Cleaner", {0.0});
    CHECK(LargestDifference(fixture.Run(scene.input, 24, &scene.depth), own) <= 12);
    CHECK(log.releases == releases + 1);
    REQUIRE(log.frames.size() == 4);
    REQUIRE(validation_errors == 0);
}

TEST_CASE("Scene capture: collects the triangles of the scene", "[vulkan]") {
    REQUIRE_RAYS();
    const bool shared = GENERATE(false, true);
    CAPTURE(shared);
    TriangleScene scene{fixture};
    constexpr VkExtent2D screen{WIDTH, HEIGHT};
    SceneCapture capture{*gpu->device, *gpu->allocator, *gpu->scheduler};
    GameDepth depth{*gpu, capture, screen};
    GameDepth other{*gpu, capture, {HEIGHT, HEIGHT}};
    constexpr VkFormat format = VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    const vk::Image targets[2]{CreateWrappedImage(*gpu->allocator, screen, format),
                               CreateWrappedImage(*gpu->allocator, screen, format)};
    size_t next_target = 0;
    const auto matrix = SCENE_CAMERA.WorldToClip(SCENE_ASPECT);
    const auto read = [&](GPUVAddr, std::span<float> output) {
        for (size_t i = 0; i < output.size(); ++i) {
            output[i] = i < 16 ? static_cast<float>(matrix[i]) : 0.0f;
        }
        return true;
    };
    const std::array constants{CameraFinder::Constants{0x1000, 256}};
    const auto draw = [&](GameDepth& target_depth) {
        const SceneCapture::Draw info{
            .depth = *target_depth.image,
            .depth_format = VK_FORMAT_D32_SFLOAT,
            .depth_layers{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
            .extent = target_depth.extent,
            .used_extent = target_depth.extent,
            .direction = -1,
            .view{
                .viewport{0, HEIGHT, WIDTH, -static_cast<float>(HEIGHT), 0, 1},
                .extent = screen,
                .minus_one_to_one = true,
            },
            .constants = constants,
        };
        const auto range = capture.ReserveTriangles(info, TriangleScene::NUM_TRIANGLES, false);
        if (range) {
            scene.Draw(*range);
        }
        capture.OnDraw(info, read);
        return range.has_value();
    };
    const auto frame = [&] {
        const VkImage target = *targets[next_target++ % 2];
        other.Clear();
        depth.Clear();
        int collected = 0;
        for (int i = 0; i < 12; ++i) {
            // Shadow maps are drawn in between and have no place among the triangles.
            CHECK(!draw(other));
            collected += draw(depth);
        }
        capture.OnDraw({.color = target, .extent = screen});
        capture.RequestTriangles(shared);
        const auto result = capture.OnPresent(target, screen);
        return std::pair{collected,
                         result && result->triangles ? result->triangles->num_opaque : 0};
    };
    frame();
    frame();
    // The first picture with a camera shows which depth buffer it is.
    for (int i = 0; i < 3; ++i) {
        frame();
    }
    int total = 0;
    for (int i = 0; i < 6; ++i) {
        const auto [collected, shown] = frame();
        CHECK((collected == 12 || (shared && collected == 0)));
        total += collected;
        CHECK(shown == 12 * TriangleScene::NUM_TRIANGLES);
    }
    CHECK(total == (shared ? 36 : 72));
    // After a menu the triangles are collected right away, whichever picture it was.
    for (int i = 0; i < 2; ++i) {
        for (int j = 0; j < 6; ++j) {
            capture.OnPresent(*targets[next_target % 2], screen);
            capture.RequestTriangles(shared);
        }
        CHECK(frame().first == 12);
        frame();
        frame();
    }
    gpu->scheduler->Finish();
    // The memory is given back when nobody asks any more.
    for (int i = 0; i < 12; ++i) {
        capture.OnPresent(*targets[0], screen);
    }
    CHECK(!capture.WantsTriangles());
    gpu->scheduler->Finish();
    REQUIRE(validation_errors == 0);
}

// Runs the real network. Needs an RTX card and nvngx_dlssnr.dll:
//   EDEN_TEST_DLSS5=<folder of the DLL> EDEN_TEST_PICTURE=<in.ppm> tests "[dlss5]"
// Writes one picture per model next to the input. With EDEN_TEST_DLSS5_REFUSED=<folder of a DLL that
// this card does not support>, that one is tried first and then replaced without a restart.
TEST_CASE("DLSS 5 on this graphics card", "[.dlss5]") {
    REQUIRE_GPU();
    const char* const folder = std::getenv("EDEN_TEST_DLSS5");
    const char* const picture = std::getenv("EDEN_TEST_PICTURE");
    REQUIRE(folder);
    REQUIRE(picture);
    const char* const refused = std::getenv("EDEN_TEST_DLSS5_REFUSED");
    const auto install = [&](const char* source) {
        std::filesystem::copy_file(std::filesystem::path{source} / "nvngx_dlssnr.dll",
                                   fixture.library->DlssDirectory() / "nvngx_dlssnr.dll",
                                   std::filesystem::copy_options::overwrite_existing);
    };
    install(refused ? refused : folder);
    std::ifstream file{picture, std::ios::binary};
    std::string magic;
    u32 limit{};
    file >> magic >> fixture.extent.width >> fixture.extent.height >> limit;
    file.get();
    REQUIRE(magic == "P6");
    Picture input(static_cast<size_t>(fixture.extent.width) * fixture.extent.height);
    for (auto& pixel : input) {
        file.read(reinterpret_cast<char*>(pixel.data()), 3);
        pixel[3] = 255;
    }
    REQUIRE(file.good());

    const TechniqueId id{"RL_DLSS5", "RL_DLSS5.fx"};
    fixture.library->SetValue(id.file, "Strength", {1.0});
    fixture.Enable({id});
    if (refused) {
        fixture.Run(input, 10);
        REQUIRE(fixture.library->Messages().find("does not support this graphics card") !=
                std::string::npos);
        install(folder);
        fixture.library->Reload();
    }
    for (const int model : {1, 0}) {
        fixture.library->SetValue(id.file, "Model", {static_cast<double>(model)});
        const auto output = fixture.Run(input, 90);
        const auto timings = fixture.library->Timings();
        double sum = 0.0;
        for (size_t i = 0; i < input.size(); ++i) {
            sum += std::abs(input[i][1] - output[i][1]);
        }
        std::printf("model %d: %.2f ms, average change %.2f of 255\n%s", model,
                    timings.empty() ? 0.0 : timings[0].milliseconds,
                    sum / static_cast<double>(input.size()), fixture.library->Messages().c_str());
        std::ofstream out{std::string{picture} + (model ? ".fast.ppm" : ".best.ppm"),
                          std::ios::binary};
        out << "P6\n" << fixture.extent.width << ' ' << fixture.extent.height << "\n255\n";
        for (const auto& pixel : output) {
            out.write(reinterpret_cast<const char*>(pixel.data()), 3);
        }
        CHECK(fixture.library->Messages().find("error") == std::string::npos);
        CHECK(sum > 0.0);
    }
}

// Runs ray tracing, and Ray Reconstruction when its DLL is there:
//   EDEN_TEST_RAYS=<folder for the pictures> EDEN_TEST_DLSSD=<folder of the DLL> tests "[rays]"
TEST_CASE("This graphics card: ray tracing", "[.rays]") {
    REQUIRE_RAYS();
    const char* const folder = std::getenv("EDEN_TEST_RAYS");
    const char* const library = std::getenv("EDEN_TEST_DLSSD");
    REQUIRE(folder);
    if (library) {
        std::filesystem::copy_file(std::filesystem::path{library} / "nvngx_dlssd.dll",
                                   fixture.library->DlssDirectory() / "nvngx_dlssd.dll",
                                   std::filesystem::copy_options::overwrite_existing);
    }
    fixture.extent = {1920, 960};
    const u32 width = fixture.extent.width;
    const RayScene scene{fixture};
    const TechniqueId id{"RL_RayTracing", "RL_RayTracing.fx"};
    fixture.library->SetValue(id.file, "Shade", {1.0});
    fixture.Enable({id});
    for (const int cleaner : {0, 1}) {
        fixture.library->SetValue(id.file, "Cleaner", {static_cast<double>(cleaner)});
        const auto output = fixture.Run(scene.input, 90, &scene.depth);
        const auto timings = fixture.library->Timings();
        std::printf("%s: %.2f ms\n%s", cleaner ? "Ray Reconstruction" : "Rekka",
                    timings.empty() ? 0.0 : timings[0].milliseconds,
                    fixture.library->Messages().c_str());
        // The ground looks the same all along a row, so every difference is noise.
        for (const u32 y : {scene.foot + 4, scene.foot + 40, scene.foot + 160}) {
            double sum = 0.0;
            double squares = 0.0;
            for (u32 x = width / 4; x < width * 3 / 4; ++x) {
                const double value = output[y * width + x][1];
                sum += value;
                squares += value * value;
            }
            const double mean = sum / (width / 2);
            std::printf("  row %u: light %.1f, noise %.2f\n", y, mean,
                        std::sqrt((std::max)(squares / (width / 2) - mean * mean, 0.0)));
        }
        std::ofstream out{std::filesystem::path{folder} / (cleaner ? "rr.ppm" : "own.ppm"),
                          std::ios::binary};
        out << "P6\n" << width << ' ' << fixture.extent.height << "\n255\n";
        for (const auto& pixel : output) {
            out.write(reinterpret_cast<const char*>(pixel.data()), 3);
        }
        if (cleaner == 0 || library) {
            CHECK(fixture.library->Messages().find("error") == std::string::npos);
        }
    }

    // What a game pays on top, for its triangles
    TriangleScene many{fixture};
    SceneGeometry geometry{*gpu->device, *gpu->allocator, *gpu->scheduler};
    u64 stamp = 0;
    for (const u32 num_triangles : {100'000u, 400'000u, 1'000'000u}) {
        double milliseconds = 0.0;
        for (int i = 0; i < 40; ++i) {
            for (int j = 0; j < 100; ++j) {
                const auto range = geometry.Reserve(num_triangles / 100, false);
                REQUIRE(range);
                many.Draw(*range, num_triangles / 100);
            }
            geometry.Build(scene.camera, ++stamp);
            milliseconds = geometry.Find(stamp)->milliseconds;
            geometry.Reset();
            gpu->scheduler->Finish();
        }
        std::printf("%u triangles: %.2f ms\n", num_triangles, milliseconds);
        CHECK(milliseconds > 0.0);
    }
}
