// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include "video_core/renderer_vulkan/scene_camera.h"

namespace Vulkan {

namespace {

/// Draws looked at per depth buffer. Enough for a vote, and cheap.
constexpr u32 MAX_DRAWS = 64;
constexpr size_t MAX_SCANS = 192;
/// Camera data is near the start of its buffer.
constexpr u32 MAX_SCAN_SIZE = 4096;
/// Constant buffers are read in steps of one vector.
constexpr size_t STEP = 4;

using Vector = std::array<double, 3>;

double Dot(const Vector& a, const Vector& b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

double Length(const Vector& a) {
    return std::sqrt(Dot(a, a));
}

bool IsCamera(const Matrix& m, double aspect) {
    const Vector x{m[0], m[1], m[2]};
    const Vector y{m[4], m[5], m[6]};
    const Vector z{m[8], m[9], m[10]};
    const Vector w{m[12], m[13], m[14]};
    // The last row is the direction of the camera.
    if (std::abs(Length(w) - 1.0) > 1e-3) {
        return false;
    }
    const double width = Length(x);
    const double height = Length(y);
    if (width < 0.05 || width > 50.0 || std::abs(height / width / aspect - 1.0) > 0.03) {
        return false;
    }
    // Some games move the picture by a part of a pixel, so allow a small angle.
    constexpr double tolerance = 0.01;
    if (std::abs(Dot(x, w)) > tolerance * width || std::abs(Dot(y, w)) > tolerance * height ||
        std::abs(Dot(x, y)) > tolerance * width * height) {
        return false;
    }
    // Depth only depends on the distance along the direction of the camera.
    const double along = Dot(z, w);
    const Vector rest{z[0] - along * w[0], z[1] - along * w[1], z[2] - along * w[2]};
    if (Length(rest) > 1e-3 || std::abs(along) > 100.0) {
        return false;
    }
    // Without a difference to the last row there would be no depth at all.
    if (std::abs(m[11] - along * m[15]) < 1e-6) {
        return false;
    }
    // A camera at the origin that looks along an axis is a projection without a view.
    const bool has_view = m[3] != 0.0 || m[7] != 0.0 || m[15] != 0.0 ||
                          std::ranges::count(w, 0.0) != 2 || std::ranges::count(x, 0.0) != 2;
    return has_view;
}

} // Anonymous namespace

Matrix Multiply(const Matrix& a, const Matrix& b) {
    Matrix result{};
    for (size_t row = 0; row < 4; ++row) {
        for (size_t column = 0; column < 4; ++column) {
            for (size_t i = 0; i < 4; ++i) {
                result[row * 4 + column] += a[row * 4 + i] * b[i * 4 + column];
            }
        }
    }
    return result;
}

std::optional<Matrix> Invert(const Matrix& matrix) {
    Matrix left = matrix;
    Matrix right{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (size_t column = 0; column < 4; ++column) {
        size_t pivot = column;
        for (size_t row = column + 1; row < 4; ++row) {
            if (std::abs(left[row * 4 + column]) > std::abs(left[pivot * 4 + column])) {
                pivot = row;
            }
        }
        const double value = left[pivot * 4 + column];
        if (!std::isfinite(value) || std::abs(value) < 1e-14) {
            return std::nullopt;
        }
        for (size_t i = 0; i < 4; ++i) {
            std::swap(left[pivot * 4 + i], left[column * 4 + i]);
            std::swap(right[pivot * 4 + i], right[column * 4 + i]);
            left[column * 4 + i] /= value;
            right[column * 4 + i] /= value;
        }
        for (size_t row = 0; row < 4; ++row) {
            const double factor = left[row * 4 + column];
            if (row == column || factor == 0.0) {
                continue;
            }
            for (size_t i = 0; i < 4; ++i) {
                left[row * 4 + i] -= factor * left[column * 4 + i];
                right[row * 4 + i] -= factor * right[column * 4 + i];
            }
        }
    }
    return right;
}

std::optional<Matrix> SceneCamera::ScreenTo(const SceneCamera& other) const {
    const auto inverse = Invert(world_to_screen);
    return inverse ? std::optional{Multiply(other.world_to_screen, *inverse)} : std::nullopt;
}

std::optional<Matrix> MatchCamera(std::span<const float, 16> values, float aspect) {
    // Most numbers fail this test, so it comes first.
    const auto is_unit = [&](size_t a, size_t b, size_t c) {
        const float sum = values[a] * values[a] + values[b] * values[b] + values[c] * values[c];
        return sum > 0.995f && sum < 1.005f;
    };
    const bool by_rows = is_unit(12, 13, 14);
    const bool by_columns = is_unit(3, 7, 11);
    if ((!by_rows && !by_columns) ||
        !std::ranges::all_of(values, [](float value) { return std::isfinite(value); })) {
        return std::nullopt;
    }
    Matrix matrix;
    if (by_rows) {
        std::ranges::copy(values, matrix.begin());
        if (IsCamera(matrix, aspect)) {
            return matrix;
        }
    }
    if (by_columns) {
        for (size_t i = 0; i < 16; ++i) {
            matrix[i] = values[(i % 4) * 4 + i / 4];
        }
        if (IsCamera(matrix, aspect)) {
            return matrix;
        }
    }
    return std::nullopt;
}

void CameraFinder::Vote(size_t index) {
    auto& candidate = candidates[index];
    // One draw may have the same matrix in several places.
    if (candidate.last_draw != num_draws) {
        candidate.last_draw = num_draws;
        ++candidate.draws;
    }
}

size_t CameraFinder::AddCandidate(const Matrix& matrix, const View& view) {
    const auto it = std::ranges::find(candidates, matrix, &Candidate::matrix);
    if (it != candidates.end()) {
        return static_cast<size_t>(it - candidates.begin());
    }
    candidates.push_back({.matrix = matrix, .view = view});
    return candidates.size() - 1;
}

void CameraFinder::OnDraw(std::span<const Constants> constants, const View& view,
                          const Reader& read) {
    if (num_draws >= MAX_DRAWS || view.viewport.width == 0.0f || view.viewport.height == 0.0f) {
        return;
    }
    ++num_draws;
    const float aspect = std::abs(view.viewport.width / view.viewport.height);
    for (const auto& [address, size] : constants) {
        if (address == 0 || size < 64) {
            continue;
        }
        if (std::ranges::find(scanned, address) != scanned.end()) {
            // The game may have written new numbers to the same place.
            for (auto& place : places) {
                if (place.address < address || place.address + 64 > address + size) {
                    continue;
                }
                std::array<float, 16> values;
                if (!read(place.address, values)) {
                    continue;
                }
                if (std::memcmp(values.data(), place.values.data(), sizeof(values)) != 0) {
                    const auto matrix = MatchCamera(values, aspect);
                    if (!matrix) {
                        continue;
                    }
                    place.values = values;
                    place.candidate = AddCandidate(*matrix, view);
                }
                Vote(place.candidate);
            }
            continue;
        }
        if (scanned.size() >= MAX_SCANS) {
            continue;
        }
        scanned.push_back(address);
        buffer.resize((std::min)(size, MAX_SCAN_SIZE) / sizeof(float));
        if (!read(address, buffer)) {
            continue;
        }
        for (size_t i = 0; i + 16 <= buffer.size(); i += STEP) {
            const auto values = std::span{buffer}.subspan(i).first<16>();
            if (const auto matrix = MatchCamera(values, aspect)) {
                auto& place = places.emplace_back();
                place.address = address + i * sizeof(float);
                std::ranges::copy(values, place.values.begin());
                place.candidate = AddCandidate(*matrix, view);
                Vote(place.candidate);
            }
        }
    }
}

std::optional<CameraFinder::Result> CameraFinder::Find(std::span<const Matrix> history) const {
    const Candidate* best = nullptr;
    for (const auto& candidate : candidates) {
        if (!best || candidate.draws > best->draws) {
            best = &candidate;
        }
    }
    // One draw proves nothing, it may be the matrix of an object.
    if (!best || best->draws < 2) {
        return std::nullopt;
    }
    const auto age = [&](const Candidate& candidate) {
        return std::ranges::find(history, candidate.matrix) - history.begin();
    };
    const auto is_new = [&](const Candidate& candidate) {
        return age(candidate) == static_cast<std::ptrdiff_t>(history.size());
    };
    // The history has the newest camera first.
    const auto is_strong = [&](const Candidate& candidate) {
        return candidate.draws * 4 >= best->draws * 3;
    };
    const Candidate* result = best;
    for (const auto& candidate : candidates) {
        if (!is_strong(candidate) || is_new(*result)) {
            continue;
        }
        if (is_new(candidate) || age(candidate) < age(*result)) {
            result = &candidate;
        }
    }
    Result found{result->matrix, result->view};
    for (const auto& candidate : candidates) {
        if (&candidate != result && is_strong(candidate)) {
            found.others.push_back(candidate.matrix);
        }
    }
    return found;
}

void RememberCamera(std::vector<Matrix>& history, const CameraFinder::Result& result) {
    std::vector<Matrix> updated{result.world_to_clip};
    const auto add = [&updated](const Matrix& matrix) {
        if (updated.size() < 8 && std::ranges::find(updated, matrix) == updated.end()) {
            updated.push_back(matrix);
        }
    };
    std::ranges::for_each(result.others, add);
    std::ranges::for_each(history, add);
    history = std::move(updated);
}

SceneCamera MakeSceneCamera(const CameraFinder::Result& result, VkExtent2D used_extent) {
    const auto& viewport = result.view.viewport;
    const double width = used_extent.width;
    const double height = used_extent.height;
    const double depth = static_cast<double>(viewport.maxDepth) - viewport.minDepth;
    const double depth_scale = result.view.minus_one_to_one ? depth * 0.5 : depth;
    const double depth_offset =
        viewport.minDepth + (result.view.minus_one_to_one ? depth * 0.5 : 0.0);
    const Matrix clip_to_screen{
        viewport.width * 0.5 / width,
        0,
        0,
        (viewport.x + viewport.width * 0.5) / width,
        0,
        viewport.height * 0.5 / height,
        0,
        (viewport.y + viewport.height * 0.5) / height,
        0,
        0,
        depth_scale,
        depth_offset,
        0,
        0,
        0,
        1,
    };
    return {
        .world_to_clip = result.world_to_clip,
        .world_to_screen = Multiply(clip_to_screen, result.world_to_clip),
    };
}

} // namespace Vulkan
