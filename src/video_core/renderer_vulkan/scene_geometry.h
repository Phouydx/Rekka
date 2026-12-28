// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <list>
#include <optional>

#include "common/common_types.h"
#include "video_core/renderer_vulkan/scene_camera.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class Device;
class MemoryAllocator;
class Scheduler;

/// The triangles of a finished picture, ready for rays. The camera of the picture is at the origin.
struct SceneTriangles {
    VkDeviceAddress structure{}; ///< Top level acceleration structure
    VkDeviceAddress positions{}; ///< Three packed positions for each triangle
    u32 num_opaque{};
    u32 first_masked{}; ///< Triangles with holes start here
    u32 num_masked{};
    double milliseconds{}; ///< What collecting them and building the structure lately cost
};

/// Collects the triangles that a game draws and builds a structure for ray tracing from them.
///
/// The vertex shaders of the game write the triangles with transform feedback, exactly as they
/// sent them to the screen. With the camera, that can be undone.
class SceneGeometry {
public:
    /// A part of the buffer for one draw. Every vertex takes four numbers.
    struct Range {
        VkBuffer buffer{};
        VkDeviceSize offset{};
        VkDeviceSize size{};
        VkQueryPool queries{}; ///< When set, write a timestamp before and one after the draw
        u32 first_query{};
    };

    explicit SceneGeometry(const Device& device, MemoryAllocator& allocator, Scheduler& scheduler,
                           u32 max_triangles = 1'500'000);
    ~SceneGeometry();

    /// Makes room for a draw, or returns nothing when the buffer is full. Masked triangles have a
    /// fragment shader that may leave holes in them.
    std::optional<Range> Reserve(u32 num_triangles, bool masked);
    /// Whether anything was reserved since the last reset.
    bool HasTriangles() const {
        return num_opaque + num_masked != 0;
    }
    /// Builds the structure from what was collected. Has to be recorded before the reset.
    void Build(const SceneCamera& camera, u64 stamp);
    /// Uses the structure of the last picture for this one as well, seen from another place.
    void Share(const SceneCamera& camera, u64 stamp);
    /// The picture that a structure was last built for.
    u64 LastBuild() const {
        return last_build;
    }
    /// Forgets the triangles, the next ones belong to another picture.
    void Reset();
    /// Finds the structure that was built for a picture.
    std::optional<SceneTriangles> Find(u64 stamp) const;

private:
    struct Structure {
        vk::Buffer buffer;
        vk::AccelerationStructure handle;
        VkDeviceSize size{};
    };
    struct Slot {
        u64 stamp{};
        SceneTriangles triangles;
        vk::Buffer positions;
        VkDeviceSize positions_size{};
        Structure bottom;
        Structure top;
        size_t source{}; ///< Slot with the triangles, another one when they are shared
        std::array<double, 3> eye{};
    };
    struct TopCommands;
    /// Something the graphics card may still be using.
    struct Retired {
        vk::Buffer buffer;
        vk::AccelerationStructure handle;
        u64 tick{};
    };

    vk::Buffer CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage) const;
    void Retire(vk::Buffer&& buffer, vk::AccelerationStructure&& handle = {});
    void Resize(Structure& structure, VkDeviceSize size, VkAccelerationStructureTypeKHR type);
    void Fill(VkDeviceSize offset, VkDeviceSize size);
    void PrepareTop(TopCommands& commands, size_t source_index, const std::array<double, 3>& moved,
                    size_t slot_index);
    VkDeviceAddress Scratch(VkDeviceSize size);
    void StartTiming();
    void ReadTiming();

    const Device& device;
    MemoryAllocator& allocator;
    Scheduler& scheduler;
    const u32 max_triangles;

    vk::Buffer collected; ///< Opaque triangles from the start, masked ones from the end
    u32 num_opaque{};
    u32 num_masked{};

    vk::PipelineLayout pipeline_layout;
    vk::Pipeline pipeline;
    vk::Buffer instance;
    vk::Buffer scratch;
    VkDeviceSize scratch_size{};
    std::array<Slot, 3> slots;
    size_t next_slot{};
    u64 last_build{};
    size_t last_build_slot{};

    /// One picture is measured at a time.
    enum class Timing { Off, Collecting, Waiting };
    vk::QueryPool queries;
    Timing timing{Timing::Off};
    u32 num_queries{};    ///< Two for each draw so far
    u32 num_draws{};      ///< Also the ones that there was no query for
    u32 num_timed{};      ///< Draws in the picture that is waited for
    double untimed_scale{1.0};
    u64 timing_tick{};
    double milliseconds{};
    std::list<Retired> retired;
};

/// The part of a camera that turns and stretches, with its inverse, as rows of three numbers. The
/// rows give screen x and y times distance, and distance, or the same before the viewport.
struct CameraRows {
    std::array<double, 9> forward{};
    std::array<double, 9> inverse{};
};
std::optional<CameraRows> MakeCameraRows(const Matrix& matrix);
/// The place of a camera in the world.
std::array<double, 3> CameraEye(const Matrix& matrix, const CameraRows& rows);

} // namespace Vulkan
