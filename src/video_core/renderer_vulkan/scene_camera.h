// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "common/common_types.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {

/// Four rows of four numbers, used with column vectors.
using Matrix = std::array<double, 16>;

Matrix Multiply(const Matrix& a, const Matrix& b);
std::optional<Matrix> Invert(const Matrix& matrix);

/// The camera a picture was drawn with.
struct SceneCamera {
    Matrix world_to_clip{};
    /// Gives x and y from 0 to 1 over the used part of the picture, y down, and the value in the
    /// depth buffer, after dividing by w.
    Matrix world_to_screen{};

    /// Moves a point on the screen of this camera to the screen of another one.
    std::optional<Matrix> ScreenTo(const SceneCamera& other) const;
};

/// Checks whether 16 numbers are the view and projection of a perspective camera with the given
/// shape, stored by rows or by columns. A projection without a view does not count.
std::optional<Matrix> MatchCamera(std::span<const float, 16> values, float aspect);

/// Finds the camera in the constants that a game gives to its vertex shaders.
///
/// Nothing about the game has to be known. A camera matrix has a shape that other numbers do not
/// have by chance. The same shape also appears for single objects, but only the camera stays the
/// same from draw to draw.
class CameraFinder {
public:
    struct Constants {
        GPUVAddr address{};
        u32 size{};
    };
    struct View {
        VkViewport viewport{};
        VkExtent2D extent{};     ///< Size of the render targets
        bool minus_one_to_one{}; ///< Depth range before the viewport
    };
    using Reader = std::function<bool(GPUVAddr address, std::span<float> output)>;

    void OnDraw(std::span<const Constants> constants, const View& view, const Reader& read);

    /// Returns the camera most draws used. Games often keep the camera of the previous picture as
    /// well, so a matrix from the history is only taken when there is nothing newer.
    struct Result {
        Matrix world_to_clip{};
        View view;
        std::vector<Matrix> others{}; ///< Used by about as many draws, for the history
    };
    std::optional<Result> Find(std::span<const Matrix> history) const;

private:
    struct Place {
        GPUVAddr address{};
        std::array<float, 16> values{};
        size_t candidate{};
    };
    struct Candidate {
        Matrix matrix{};
        View view;
        u32 draws{};
        u32 last_draw{};
    };

    void Vote(size_t candidate);
    size_t AddCandidate(const Matrix& matrix, const View& view);

    std::vector<GPUVAddr> scanned;
    std::vector<Place> places;
    std::vector<Candidate> candidates;
    std::vector<float> buffer;
    u32 num_draws{};
};

/// Puts what was found at the front of the history.
void RememberCamera(std::vector<Matrix>& history, const CameraFinder::Result& result);

/// Adds the way from the clip space of a draw to its picture.
SceneCamera MakeSceneCamera(const CameraFinder::Result& result, VkExtent2D used_extent);

} // namespace Vulkan
