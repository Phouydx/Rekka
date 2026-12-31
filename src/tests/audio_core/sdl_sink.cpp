// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <SDL3/SDL.h>
#include <catch2/catch_test_macros.hpp>

#include "audio_core/sink/sink.h"
#include "audio_core/sink/sink_details.h"

TEST_CASE("The SDL sink keeps audio on when another user of it stops", "[audio_core]") {
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");
    REQUIRE(SDL_InitSubSystem(SDL_INIT_AUDIO)); // the menu music plays
    auto sink = AudioCore::Sink::CreateSinkFromID(Settings::AudioEngine::Sdl3, "auto");
    SDL_QuitSubSystem(SDL_INIT_AUDIO); // and ends after the game has started
    REQUIRE(SDL_WasInit(SDL_INIT_AUDIO) != 0);
    sink.reset();
    REQUIRE(SDL_WasInit(SDL_INIT_AUDIO) == 0);

    // Making the list of devices leaves nothing behind.
    REQUIRE_FALSE(AudioCore::Sink::GetDeviceListForSink(Settings::AudioEngine::Sdl3, false).empty());
    REQUIRE(SDL_WasInit(SDL_INIT_AUDIO) == 0);
    SDL_ResetHint(SDL_HINT_AUDIO_DRIVER);
}
