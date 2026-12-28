// SPDX-FileCopyrightText: Copyright 2026 Eden-RL Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace Common::FS {

enum class ImportMode {
    Copy,
    Move,
    Link,
};

struct ImportFolder {
    std::filesystem::path from;
    std::filesystem::path to;
};

struct ImportResult {
    bool ok{};
    std::string error;
    std::vector<std::filesystem::path> kept; ///< What was at the targets before, under a new name
};

/// Brings the data of another emulator to our folders. Data that is already there is renamed, never
/// deleted. If anything fails, everything is put back the way it was.
[[nodiscard]] ImportResult ImportUserFolders(const std::vector<ImportFolder>& folders,
                                             ImportMode mode);

/// The same place under new_root for a path inside old_root, however the path is written. Other
/// paths are returned as they are.
[[nodiscard]] std::filesystem::path MoveToRoot(const std::filesystem::path& path,
                                               const std::filesystem::path& old_root,
                                               const std::filesystem::path& new_root);

} // namespace Common::FS
