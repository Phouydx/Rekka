// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <future>
#include <memory>
#include <random>
#include <vector>

#include "common/common_types.h"
#include "video_core/renderer_vulkan/present/neural_rendering.h"
#include "video_core/renderer_vulkan/scene_capture.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace VideoCore::Effects {
class EffectLibrary;
struct CompiledEffect;
struct Preset;
} // namespace VideoCore::Effects

namespace Vulkan {

class Device;
class MemoryAllocator;
class Scheduler;

/// A finished picture as the game made it, and the same before its interface was drawn.
struct HudPicture {
    VkImageView shown{};
    VkImageView without{};
};

/// Tells a picture of the game from the next one.
struct PictureId {
    DAddr address{};
    s64 id{};      ///< Zero when nothing is known about it
    size_t mode{}; ///< What was done to it before the effects

    bool operator==(const PictureId&) const = default;
};

/// Draws the effects chosen in the shader menu over a finished frame.
class EffectChain {
public:
    explicit EffectChain(const Device& device, MemoryAllocator& allocator, Scheduler& scheduler,
                         VideoCore::Effects::EffectLibrary& library);
    ~EffectChain();

    /// How long the effects stay loaded after they were switched off.
    static constexpr u32 FRAMES_UNTIL_RELEASE = 600;

    /// Replaces the image with the processed one, or leaves it alone when nothing is ready.
    /// With wait set, this call blocks until the effects have been compiled. With a HUD picture,
    /// the effects neither see nor change the interface. The same picture may come again, for a
    /// screenshot or below an overlay, and then the earlier result is used once more.
    void Draw(VkImage* inout_image, VkImageView* inout_image_view, VkExtent2D extent,
              const SceneDepth* depth = nullptr, const HudPicture* hud = nullptr,
              bool wait = false, const PictureId& picture = {});

    /// Uses other neural networks than the ones of the driver. For tests.
    void SetNeuralBackend(std::unique_ptr<NeuralBackend> backend);
    void SetReconstructionBackend(std::unique_ptr<ReconstructionBackend> backend);

    /// Whether an effect that is switched on reads the depth buffer.
    bool UsesDepth() const;
    /// Whether an effect that is switched on traces rays, and this device can do it.
    bool UsesTriangles() const;
    /// Whether these rays may use the triangles of the previous picture every second time.
    bool SharesTriangles() const;
    /// Whether the interface of the game has to be left alone.
    bool UsesHud() const;

private:
    struct Request;
    struct Resources;

    void Update(VkExtent2D extent, bool wait);
    void ReleaseResources();
    /// Reads and compiles everything the preset uses. Runs on its own thread.
    void Prepare(Request& request, u32 vendor_id, u32 device_id) const;
    std::unique_ptr<Resources> Build(const Request& request);
    void LoadValues();
    void UpdateUniforms();
    void UpdateNeural(const SceneDepth* depth);
    void UpdateRays(const SceneDepth* depth);
    void UpdateReconstruction();
    void ReadTimings(size_t slot);

    const Device& device;
    MemoryAllocator& allocator;
    Scheduler& scheduler;
    VideoCore::Effects::EffectLibrary& library;

    std::unique_ptr<NeuralBackend> neural; ///< Outlives the resources, starting it takes a while
    std::unique_ptr<ReconstructionBackend> reconstruction;
    std::unique_ptr<Resources> resources;
    std::future<std::unique_ptr<Request>> pending;
    u64 requested_revision{};
    VkExtent2D requested_extent{};
    u64 frame_count{};
    u32 inactive_frames{};
    std::minstd_rand random;
    std::chrono::steady_clock::time_point start_time;
    std::chrono::steady_clock::time_point last_time;
};

} // namespace Vulkan
