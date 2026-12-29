// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include "common/common_types.h"

namespace FrontendCommon {

enum ModInstallResult {
    Cancelled,
    Failed,
    Success,
};

std::vector<std::filesystem::path> GetModFolder(const std::string& root);

/// The name without what cannot be in the name of a folder. Empty when nothing is left.
std::string ModFolderName(std::string name);

/// Without a name, the mod keeps the one of its folder.
ModInstallResult InstallMod(const std::filesystem::path &path, const u64 program_id, const bool copy = true, const std::string &name = {});
}
