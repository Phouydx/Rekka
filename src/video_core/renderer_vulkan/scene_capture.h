// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <optional>
#include <vector>

#include "common/common_types.h"
#include "video_core/renderer_vulkan/scene_camera.h"
#include "video_core/renderer_vulkan/scene_geometry.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class Device;
class MemoryAllocator;
class Scheduler;

/// The depth buffer that belongs to a finished picture.
struct SceneDepth {
    VkImage image{};
    VkImageView view{}; ///< Depth aspect only
    VkExtent2D extent{};
    VkExtent2D used_extent{};               ///< The part the game draws to
    std::array<float, 2> shown{1.0f, 1.0f}; ///< Part of the picture that it covers
    bool reversed{};                        ///< 1 is at the camera
    /// The camera of this picture and of the one before. Not every game has one that is found.
    std::optional<SceneCamera> camera{};
    std::optional<SceneCamera> previous_camera{};
    bool repeated{};                           ///< The same picture as in the last call
    std::optional<SceneTriangles> triangles{}; ///< For ray tracing, in the space of the camera
};

/// Finds the depth buffer of the main scene in any game and keeps a copy of it.
///
/// Games reuse and clear their depth buffer, and the emulator shows a picture some time after the
/// game finished it, often when the next one is already being drawn. So depth is copied while the
/// game draws, and every copy is tied to the picture that it belongs to.
///
/// A picture starts after the last draw to one display image and ends with the last draw to the
/// next one. The depth buffer with the most draws in that time, and with the shape of the screen,
/// is taken to be the scene.
class SceneCapture {
public:
    struct Draw {
        VkImage color{}; ///< First color target, if any
        VkImage depth{}; ///< Null when the draw does not test depth
        VkFormat depth_format{};
        VkImageSubresourceLayers depth_layers{};
        VkExtent2D extent{};      ///< Size of the render targets
        VkExtent2D used_extent{}; ///< Bottom right corner of the viewport
        int direction{};          ///< 1 when nearer is greater, -1 when it is less, 0 if unknown
        CameraFinder::View view{};
        std::span<const CameraFinder::Constants> constants{}; ///< Of the vertex shader
    };

    explicit SceneCapture(const Device& device, MemoryAllocator& allocator, Scheduler& scheduler);
    ~SceneCapture();

    /// Somebody uses the depth. Without calls to this, nothing is tracked or copied.
    void Request() {
        requested_presents = 8;
    }
    bool IsActive() const {
        return requested_presents != 0;
    }

    /// Like Request, but for the triangles of the scene as well. Needs a device that supports ray
    /// tracing, and a game whose camera is found. Shared ones are only collected for every second
    /// picture, and used for the next one too.
    void RequestTriangles(bool shared = false);
    bool WantsTriangles() const {
        return requested_triangles != 0;
    }
    /// Asks for a place where the triangles of a draw can be written. Call before OnDraw.
    std::optional<SceneGeometry::Range> ReserveTriangles(const Draw& draw, u32 num_triangles,
                                                         bool masked);

    /// Call after recording a draw. The function reads the memory of the game.
    void OnDraw(const Draw& draw, const CameraFinder::Reader& read = {});
    /// Call before recording a clear of a depth buffer.
    void OnDepthClear(VkImage depth);
    /// Call when a picture is about to be shown. Returns its depth, if there is any.
    std::optional<SceneDepth> OnPresent(VkImage color, VkExtent2D extent);

private:
    static constexpr int NONE = -1;

    /// Draws to one depth buffer since it was last cleared.
    struct Segment {
        Draw info;
        u32 draws{};
        int votes{};
        bool attached{}; ///< Belongs to the attached picture, not to the pending one
        u64 last_present{};
        CameraFinder camera;
    };
    struct Shot {
        vk::Image image;
        vk::ImageView view;
        VkFormat format{};
        VkExtent2D extent{};
        VkExtent2D used_extent{};
        bool reversed{};
        u32 score{};
        VkImage owner{};
        u64 stamp{};
        std::optional<SceneCamera> camera;
    };

    /// An image the graphics card may still be using.
    struct Retired {
        vk::Image image;
        vk::ImageView view;
        u64 tick{};
    };

    bool LooksLikeScreen(const Draw& draw) const;
    bool IsDisplayImage(VkImage image) const;
    void Attach(VkImage color);
    /// Copies the best segment of a picture when it beats what was copied before.
    void CaptureBest(bool attached);
    void Capture(const Segment& segment);
    /// Forgets collected triangles when the depth buffer they belong to started over.
    void ReleaseTriangles();
    static bool Matches(const Shot& shot, const Draw& info);
    int AcquireShot(const Draw& info);
    void Allocate(Shot& shot, VkFormat format, VkExtent2D extent);
    std::optional<SceneDepth> Result(int index);

    const Device& device;
    MemoryAllocator& allocator;
    Scheduler& scheduler;

    std::vector<Segment> segments;
    std::array<Shot, 10> shots;
    std::vector<Retired> retired;
    int attached_shot{NONE}; ///< Picture that is being drawn to its display image
    int pending_shot{NONE};  ///< Picture whose display image is not known yet
    VkImage attached_owner{};
    std::array<VkImage, 8> display_images{};
    size_t next_display_image{};
    VkExtent2D display_extent{};
    u64 present_count{};
    u64 last_attach{}; ///< Present count when a game last drew to a display image
    u64 stamp{};
    u32 requested_presents{};

    std::optional<SceneGeometry> geometry;
    bool geometry_failed{};
    u32 requested_triangles{};
    bool share_triangles{};
    bool skip_triangles{}; ///< The picture that is being drawn uses the ones of the last
    u64 last_build{};      ///< Present count when triangles were last collected
    VkImage geometry_depth{}; ///< Depth buffer that the collected triangles belong to
    /// Depth buffers that turned out to be the scene. Only their draws are worth collecting.
    std::array<VkImage, 4> scene_depths{};
    size_t next_scene_depth{};

    std::vector<Matrix> camera_history; ///< Newest first
    u64 shown_stamp{};
    std::optional<SceneCamera> shown_camera;
    std::optional<SceneCamera> previous_camera;
    bool had_camera{};
};

} // namespace Vulkan
