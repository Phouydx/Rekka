// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef DATA_MANAGER_H
#define DATA_MANAGER_H

#include "common/common_types.h"
#include <optional>
#include <string>
#include <vector>
#include <filesystem>

namespace FrontendCommon::DataManager {

enum class DataDir { Saves, UserNand, SysNand, Mods, Shaders };

const std::filesystem::path GetDataDir(DataDir dir, const std::string &user_id = "");
const std::string GetDataDirString(DataDir dir, const std::string &user_id = "");

u64 ClearDir(DataDir dir, const std::string &user_id = "");

/// Puts new_dir in the place of dir. The old folder is back in its place when that fails.
bool ReplaceDir(const std::filesystem::path &new_dir, const std::filesystem::path &dir);

/// Copies a folder into backups_dir, under the current date and time. Returns the new folder, or
/// nothing if there is nothing to copy or it failed.
std::optional<std::filesystem::path> BackupDir(const std::filesystem::path &dir, const std::filesystem::path &backups_dir);

/// The finished backups in a folder, newest first.
std::vector<std::filesystem::path> ListBackups(const std::filesystem::path &backups_dir);

/// Puts a backup in the place of dir. What was there before is backed up first.
bool RestoreDir(const std::filesystem::path &backup, const std::filesystem::path &dir, const std::filesystem::path &backups_dir);

std::string ReadableBytesSize(u64 size) noexcept;

u64 DataDirSize(DataDir dir);

}; // namespace FrontendCommon::DataManager

#endif // DATA_MANAGER_H
