// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "common/settings.h"

TEST_CASE("Speed: the hotkeys only last until the game stops", "[common]") {
    auto& limited = Settings::values.use_speed_limit;
    const bool saved = GENERATE(true, false);
    limited.SetValue(saved);

    SECTION("nothing pressed") {}
    SECTION("unlocked and locked") {
        Settings::ToggleStandardMode();
        CHECK(limited.GetValue() != saved);
    }
    SECTION("turbo") {
        Settings::ToggleTurboMode();
        CHECK(limited.GetValue());
    }
    SECTION("slow, then turbo, then unlocked") {
        Settings::ToggleSlowMode();
        Settings::ToggleTurboMode();
        Settings::ToggleStandardMode();
    }
    Settings::EndSpeedMode();
    CHECK(limited.GetValue() == saved);
    CHECK(Settings::values.current_speed_mode.GetValue() == Settings::SpeedMode::Standard);

    // A choice in the settings during the next game stays.
    limited.SetValue(!saved);
    Settings::EndSpeedMode();
    CHECK(limited.GetValue() == !saved);
    limited.SetValue(true);
}
