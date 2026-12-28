// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include "common/common_types.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

class Device;

/// An image in the general layout.
struct NeuralImage {
    VkImage image{};
    VkImageView view{};
    VkFormat format{};
    bool writable{};
};

/// One picture for DLSS 5. All images have the same size.
struct NeuralFrame {
    NeuralImage color;  ///< Gamma encoded, as shown on the screen
    NeuralImage depth;  ///< 1 at the camera, 0 far away
    NeuralImage motion; ///< Pixels to where a point was in the previous picture
    NeuralImage output;
    VkExtent2D extent{};
    u32 model{}; ///< 1 is the detailed model, 2 the fast one
    float structure{};
    float tone{};
    float skin{};
    bool reset{}; ///< The previous picture has nothing to do with this one
};

/// The noisy light from ray tracing, for DLSS Ray Reconstruction. All images have the same size.
struct ReconstructionFrame {
    NeuralImage light;    ///< Linear light, and how open the place is
    NeuralImage depth;    ///< 1 at the camera, 0 far away
    NeuralImage motion;   ///< Pixels to where a point was in the previous picture
    NeuralImage normal;   ///< Direction of the surface in the world
    NeuralImage diffuse;  ///< Color of the surface. The light has none in it, so this is white.
    NeuralImage specular; ///< Black, nothing shines
    NeuralImage output;   ///< Like the light, without noise
    VkExtent2D extent{};
    float milliseconds{}; ///< Since the previous picture
    bool reset{};         ///< The previous picture has nothing to do with this one
};

/// Runs a neural network of the graphics driver on a picture.
template <typename Frame>
class NeuralNetwork {
public:
    virtual ~NeuralNetwork() = default;

    /// Records the work, on the thread that records command buffers. Returns false when it failed,
    /// and nothing was written to the output. The size and model may only change after Release.
    virtual bool Record(VkCommandBuffer cmdbuf, const Frame& frame) = 0;
    /// Frees the model, and the whole library when it failed. Neither the device nor the recording thread may use it any more.
    virtual void Release() = 0;
    /// Why it does not work, or empty.
    virtual std::string Error() const = 0;
};
using NeuralBackend = NeuralNetwork<NeuralFrame>;
using ReconstructionBackend = NeuralNetwork<ReconstructionFrame>;

/// Loads DLSS 5 from a folder. Always returns an object, its Error says when it cannot be used.
std::unique_ptr<NeuralBackend> CreateNeuralBackend(const Device& device,
                                                   const std::filesystem::path& folder);

/// The same for DLSS Ray Reconstruction.
std::unique_ptr<ReconstructionBackend> CreateReconstructionBackend(
    const Device& device, const std::filesystem::path& folder);

} // namespace Vulkan
