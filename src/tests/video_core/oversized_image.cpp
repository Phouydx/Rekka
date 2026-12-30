// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/util.h"

namespace {
VideoCommon::ImageInfo Layered(s32 layers) {
    VideoCommon::ImageInfo info;
    info.format = VideoCore::Surface::PixelFormat::A8B8G8R8_UNORM;
    info.type = VideoCommon::ImageType::e2D;
    info.size = {.width = 288, .height = 52, .depth = 1};
    info.resources = {.levels = 1, .layers = layers};
    info.layer_stride = 1179648;
    return info;
}
} // Anonymous namespace

TEST_CASE("TextureCache: An image larger than any console memory is refused", "[video_core]") {
    // Seen in Tears of the Kingdom after misread commands: 20 GiB in 18432 layers
    REQUIRE(VideoCommon::IsImpossiblyLarge(Layered(18432)));
    REQUIRE_FALSE(VideoCommon::IsImpossiblyLarge(Layered(2048)));
    REQUIRE_FALSE(VideoCommon::IsImpossiblyLarge(Layered(1)));
}
