// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string_view>
#include <vector>
#include "core/memory/dmnt_cheat_types.h"

namespace Core::Memory {

struct CheatList {
    std::vector<CheatEntry> cheats;

    void Append(CheatList other);
};

class CheatParser {
public:
    virtual ~CheatParser();

    [[nodiscard]] virtual CheatList Parse(std::string_view data) const = 0;
};

class TextCheatParser final : public CheatParser {
public:
    ~TextCheatParser() override;

    [[nodiscard]] CheatList Parse(std::string_view data) const override;
};

} // namespace Core::Memory
