// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "rekka/shell/music_loop.h"

namespace {
using RekkaUI::LocatePcm;
using RekkaUI::LoopPlayer;

void AddChunk(std::vector<u8>& file, std::string_view name, const std::vector<u8>& content) {
    file.insert(file.end(), name.begin(), name.end());
    for (int i = 0; i < 4; ++i) {
        file.push_back(static_cast<u8>(content.size() >> (8 * i)));
    }
    file.insert(file.end(), content.begin(), content.end());
    if (content.size() % 2 != 0) {
        file.push_back(0);
    }
}

const std::vector<u8> Format{1, 0, 2, 0, 0x80, 0xbb, 0, 0, 0, 0xee, 2, 0, 4, 0, 16, 0};

std::vector<u8> RiffStart() {
    return {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E'};
}

/// A ramp of frames: the left channel counts up from `first`, the right is its mirror.
std::vector<u8> Ramp(int first, int frames) {
    std::vector<u8> bytes;
    for (int i = 0; i < frames; ++i) {
        for (const int value : {first + i, -(first + i)}) {
            bytes.push_back(static_cast<u8>(value));
            bytes.push_back(static_cast<u8>(value >> 8));
        }
    }
    return bytes;
}
} // namespace

TEST_CASE("PCM is located among other RIFF chunks", "[common]") {
    auto file = RiffStart();
    AddChunk(file, "LIST", {1, 2, 3});
    AddChunk(file, "fmt ", Format);
    AddChunk(file, "data", Ramp(5, 3));
    AddChunk(file, "JUNK", {9, 9, 9, 9, 9});
    const auto pcm = LocatePcm(file);
    REQUIRE(pcm);
    REQUIRE(std::vector<u8>(pcm->begin(), pcm->end()) == Ramp(5, 3));

    // Truncating the file anywhere must not make it read past the end.
    for (std::size_t size = 0; size < file.size(); ++size) {
        const std::vector<u8> part(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(size));
        const auto found = LocatePcm(part);
        REQUIRE((!found || found->size() == 12));
    }
}

TEST_CASE("A WAV with another sample format is rejected", "[common]") {
    auto format = Format;
    format[4] = 0x44; // wrong sample rate
    auto file = RiffStart();
    AddChunk(file, "fmt ", format);
    AddChunk(file, "data", Ramp(5, 3));
    REQUIRE_FALSE(LocatePcm(file));
}

TEST_CASE("Loop wraps around without a seam", "[common]") {
    const auto bytes = Ramp(1000, 700);
    LoopPlayer loop(bytes);
    std::vector<s16> out(2 * 48000);
    loop.MixInto(out, 1.0f); // fades in
    loop.MixInto(out, 1.0f);
    int expected = out[0];
    for (std::size_t i = 0; i < out.size(); i += 2) {
        REQUIRE(out[i] == expected);
        REQUIRE(out[i + 1] == -expected);
        expected = expected == 1699 ? 1000 : expected + 1;
    }
}

TEST_CASE("Loop fades and holds still while muted", "[common]") {
    std::vector<u8> bytes;
    for (int i = 0; i < 2000; ++i) { // constant 10000
        bytes.push_back(0x10);
        bytes.push_back(0x27);
    }
    LoopPlayer loop(bytes);
    std::vector<s16> out(2 * 48000);
    const auto largest_step = [&out] {
        int largest = 0;
        for (std::size_t i = 2; i < out.size(); i += 2) {
            largest = std::max(largest, std::abs(out[i] - out[i - 2]));
        }
        return largest;
    };
    REQUIRE(loop.Silent());
    loop.MixInto(out, 0.5f);
    REQUIRE(out.front() == 0);
    REQUIRE(out.back() == 5000);
    REQUIRE(largest_step() <= 3);
    REQUIRE_FALSE(loop.Silent());
    loop.MixInto(out, 0.0f);
    REQUIRE(out.front() > 4900);
    REQUIRE(largest_step() <= 3);
    REQUIRE(out.back() == 0);
    REQUIRE(loop.Silent());

    // It carries on from where it stopped.
    const auto ramp = Ramp(1000, 700);
    LoopPlayer counted(ramp);
    std::vector<s16> some(2 * 100);
    counted.MixInto(some, 0.0f);
    std::vector<s16> rest(2 * 48000);
    counted.MixInto(rest, 1.0f);
    REQUIRE(rest[2 * 40000] == 1000 + 40000 % 700);
}
