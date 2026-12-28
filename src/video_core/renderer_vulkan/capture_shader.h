// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

#include "common/common_types.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class Device;

/// Changes a vertex shader so that it writes its positions to transform feedback buffer 0, four
/// numbers for each vertex. Returns nothing when the shader has no position, or uses transform
/// feedback itself.
std::vector<u32> CapturePositions(std::span<const u32> spirv);

/// A vertex shader of a game that hands over its triangles. Most of these are never needed, so the
/// code is kept packed until then.
class CaptureShader {
public:
    explicit CaptureShader(std::span<const u32> spirv);

    /// Returns null when the shader cannot do this.
    VkShaderModule Get(const Device& device);

private:
    std::mutex mutex;
    std::vector<u8> packed;
    vk::ShaderModule module;
};

/// Many pipelines share their vertex shader.
class CaptureShaderCache {
public:
    std::shared_ptr<CaptureShader> Get(std::span<const u32> spirv);

private:
    std::mutex mutex;
    std::unordered_map<u64, std::weak_ptr<CaptureShader>> shaders;
};

} // namespace Vulkan
