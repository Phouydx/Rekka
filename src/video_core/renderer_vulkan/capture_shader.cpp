// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstring>

#include <spirv/unified1/spirv.hpp>

#include "common/cityhash.h"
#include "common/zstd_compression.h"
#include "video_core/renderer_vulkan/capture_shader.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/vulkan_common/vulkan_device.h"

namespace Vulkan {

std::vector<u32> CapturePositions(std::span<const u32> spirv) {
    constexpr size_t HEADER_WORDS = 5;
    if (spirv.size() < HEADER_WORDS || spirv[0] != spv::MagicNumber) {
        return {};
    }
    size_t capabilities_end{};
    size_t modes_end{};       ///< Execution modes may stand here
    size_t annotations_end{}; ///< Decorations may stand here
    u32 entry_point{};
    u32 position{};
    for (size_t offset = HEADER_WORDS; offset < spirv.size();) {
        const u32 op = spirv[offset] & spv::OpCodeMask;
        const u32 length = spirv[offset] >> spv::WordCountShift;
        if (length == 0 || offset + length > spirv.size()) {
            return {};
        }
        const std::span<const u32> words = spirv.subspan(offset, length);
        if (op == spv::OpFunction) {
            break;
        }
        const size_t end = offset + length;
        if (op == spv::OpCapability) {
            capabilities_end = end;
            if (words[1] == spv::CapabilityTransformFeedback) {
                return {};
            }
        } else if (op == spv::OpEntryPoint) {
            modes_end = end;
            if (words[1] != spv::ExecutionModelVertex) {
                return {};
            }
            entry_point = words[2];
        } else if (op == spv::OpDecorate) {
            annotations_end = end;
            if (length == 4 && words[2] == spv::DecorationBuiltIn &&
                words[3] == spv::BuiltInPosition) {
                position = words[1];
            }
        }
        offset = end;
    }
    if (capabilities_end == 0 || modes_end == 0 || position == 0) {
        return {};
    }
    const auto instruction = [](spv::Op op, auto... operands) {
        return std::vector<u32>{(static_cast<u32>(sizeof...(operands) + 1) << spv::WordCountShift) |
                                    static_cast<u32>(op),
                                static_cast<u32>(operands)...};
    };
    std::vector<u32> result;
    result.reserve(spirv.size() + 32);
    size_t copied{};
    const auto copy_until = [&](size_t end) {
        result.insert(result.end(), spirv.begin() + copied, spirv.begin() + end);
        copied = end;
    };
    const auto add = [&result](const std::vector<u32>& words) {
        result.insert(result.end(), words.begin(), words.end());
    };
    copy_until(capabilities_end);
    add(instruction(spv::OpCapability, spv::CapabilityTransformFeedback));
    copy_until(modes_end);
    add(instruction(spv::OpExecutionMode, entry_point, spv::ExecutionModeXfb));
    copy_until(annotations_end);
    add(instruction(spv::OpDecorate, position, spv::DecorationOffset, 0));
    add(instruction(spv::OpDecorate, position, spv::DecorationXfbBuffer, 0));
    add(instruction(spv::OpDecorate, position, spv::DecorationXfbStride, 16));
    copy_until(spirv.size());
    return result;
}

CaptureShader::CaptureShader(std::span<const u32> spirv)
    : packed{Common::Compression::CompressDataZSTD(reinterpret_cast<const u8*>(spirv.data()),
                                                   spirv.size_bytes(), 1)} {}

VkShaderModule CaptureShader::Get(const Device& device) {
    std::scoped_lock lock{mutex};
    if (!packed.empty()) {
        const auto bytes = Common::Compression::DecompressDataZSTD(packed);
        packed = {};
        std::vector<u32> words(bytes.size() / sizeof(u32));
        std::memcpy(words.data(), bytes.data(), words.size() * sizeof(u32));
        if (const auto code = CapturePositions(words); !code.empty()) {
            module = BuildShader(device, code);
        }
    }
    return *module;
}

std::shared_ptr<CaptureShader> CaptureShaderCache::Get(std::span<const u32> spirv) {
    const u64 hash =
        Common::CityHash64(reinterpret_cast<const char*>(spirv.data()), spirv.size_bytes());
    {
        std::scoped_lock lock{mutex};
        if (const auto it = shaders.find(hash); it != shaders.end()) {
            if (auto shader = it->second.lock()) {
                return shader;
            }
        }
    }
    // Many threads build shaders at once, so do not make them wait for the packing.
    auto packed = std::make_shared<CaptureShader>(spirv);
    std::scoped_lock lock{mutex};
    auto& entry = shaders[hash];
    if (auto shader = entry.lock()) {
        return shader;
    }
    entry = packed;
    return packed;
}

} // namespace Vulkan
