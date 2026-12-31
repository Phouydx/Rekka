// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <optional>
#include <span>

#include "common/common_types.h"

namespace RekkaUI {

constexpr int kSampleRate = 48000;

/// Walks the RIFF chunks of a WAV file and returns its PCM data as a view into the buffer.
/// The file has to be 16-bit stereo at 48 kHz. Unknown chunks are skipped; the samples stay in
/// place and are not copied.
inline std::optional<std::span<const u8>> LocatePcm(std::span<const u8> file) {
    const auto tag_at = [file](std::size_t pos, const char* tag) {
        return std::memcmp(file.data() + pos, tag, 4) == 0;
    };
    const auto le = [file](std::size_t pos, std::size_t width) {
        std::size_t out = 0;
        for (std::size_t i = 0; i < width; ++i) {
            out |= static_cast<std::size_t>(file[pos + i]) << (8 * i);
        }
        return out;
    };
    if (file.size() < 12 || !tag_at(0, "RIFF") || !tag_at(8, "WAVE")) {
        return std::nullopt;
    }
    bool ok_format = false;
    for (std::size_t pos = 12; file.size() - pos >= 8;) {
        const std::size_t body = pos + 8;
        const std::size_t len = le(pos + 4, 4);
        if (len > file.size() - body) {
            break;
        }
        if (tag_at(pos, "fmt ") && len >= 16) {
            ok_format = le(body, 2) == 1 && le(body + 2, 2) == 2 &&
                        le(body + 4, 4) == kSampleRate && le(body + 14, 2) == 16;
        } else if (tag_at(pos, "data")) {
            const std::size_t aligned = len / 4 * 4;
            return ok_format && aligned > 0 ? std::optional{file.subspan(body, aligned)}
                                            : std::nullopt;
        }
        // chunks are padded to even sizes
        pos = (std::min)(body + len + len % 2, file.size());
    }
    return std::nullopt;
}

/// Repeats a PCM buffer forever without a seam and ramps the gain when the wanted level moves.
class LoopPlayer {
public:
    explicit LoopPlayer(std::span<const u8> pcm_) : pcm{pcm_} {}

    /// Writes interleaved stereo samples into `out`. Output stays zero while the gain is zero.
    void MixInto(std::span<s16> out, float target) {
        const std::size_t frames = pcm.size() / 4;
        for (std::size_t i = 0; i + 1 < out.size(); i += 2) {
            gain = target > gain ? (std::min)(target, gain + kFadeIn)
                                 : (std::max)(target, gain - kFadeOut);
            if (gain <= 0.0f || frames == 0) {
                out[i] = out[i + 1] = 0;
                continue;
            }
            std::array<s16, 2> frame;
            std::memcpy(frame.data(), pcm.data() + cursor * 4, 4);
            cursor = cursor + 1 < frames ? cursor + 1 : 0;
            for (std::size_t side = 0; side < 2; ++side) {
                out[i + side] = static_cast<s16>(
                    std::lround(static_cast<float>(frame[side]) * (std::min)(gain, 1.0f)));
            }
        }
    }

    [[nodiscard]] bool Silent() const {
        return gain <= 0.0f;
    }

private:
    static constexpr float kFadeIn = 1.0f / (0.60f * kSampleRate);
    static constexpr float kFadeOut = 1.0f / (0.15f * kSampleRate);

    std::span<const u8> pcm;
    std::size_t cursor = 0;
    float gain = 0.0f;
};

} // namespace RekkaUI
