// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <functional>
#include "data_manager.h"
#include "common/assert.h"
#include "common/fs/fs.h"
#include "common/fs/path_util.h"
#include <fmt/chrono.h>
#include <fmt/format.h>

namespace FrontendCommon::DataManager {

namespace fs = std::filesystem;

constexpr const char* UNFINISHED = ".unfinished";

const fs::path GetDataDir(DataDir dir, const std::string &user_id)
{
    const fs::path nand_dir = Common::FS::GetRekkaPath(Common::FS::RekkaPath::NANDDir);
    const fs::path save_dir = Common::FS::GetRekkaPath(Common::FS::RekkaPath::SaveDir);

    switch (dir) {
    case DataDir::Saves:
        return (save_dir / "user" / "save" / "0000000000000000" / user_id).string();
    case DataDir::UserNand:
        return (nand_dir / "user" / "Contents" / "registered").string();
    case DataDir::SysNand:
        // NB: do NOT delete save
        // that contains profile data and other stuff
        return (nand_dir / "system" / "Contents" / "registered").string();
    case DataDir::Mods:
        return Common::FS::GetRekkaPathString(Common::FS::RekkaPath::LoadDir);
    case DataDir::Shaders:
        return Common::FS::GetRekkaPathString(Common::FS::RekkaPath::ShaderDir);
    default:
        UNIMPLEMENTED();
    }

    return "";
}

const std::string GetDataDirString(DataDir dir, const std::string &user_id)
{
    auto dirString = GetDataDir(dir, user_id).string();
    std::filesystem::create_directories(dirString);
    return dirString;
}

u64 ClearDir(DataDir dir, const std::string &user_id)
{
    fs::path data_dir = GetDataDir(dir, user_id);
    std::error_code ec;
    u64 result = fs::remove_all(data_dir, ec);
    // mkpath at the end just so it actually exists
    fs::create_directories(data_dir, ec);
    return result;
}

bool ReplaceDir(const fs::path &new_dir, const fs::path &dir)
{
    auto old_dir = dir;
    old_dir += ".old";
    std::error_code ec;
    fs::remove_all(old_dir, ec);
    if (fs::exists(dir, ec)) {
        Common::FS::MoveDir(dir, old_dir, ec);
        if (ec) {
            return false;
        }
    }
    Common::FS::MoveDir(new_dir, dir, ec);
    if (ec) {
        std::error_code ignored;
        Common::FS::MoveDir(old_dir, dir, ignored);
        return false;
    }
    fs::remove_all(old_dir, ec);
    return true;
}

std::optional<fs::path> BackupDir(const fs::path &dir, const fs::path &backups_dir)
{
    std::error_code ec;
    if (!fs::is_directory(dir, ec) || fs::is_empty(dir, ec) || ec) {
        return std::nullopt;
    }
    const std::time_t now = std::time(nullptr);
    const std::string name = fmt::format("{:%Y-%m-%d %H-%M-%S}", *std::localtime(&now));
    fs::path backup = backups_dir / name;
    for (int i = 2; fs::exists(backup, ec); ++i) {
        backup = backups_dir / fmt::format("{} ({})", name, i);
    }

    auto unfinished = backup;
    unfinished += UNFINISHED;
    fs::create_directories(backups_dir, ec);
    fs::copy(dir, unfinished, fs::copy_options::recursive, ec);
    if (!ec) {
        Common::FS::MoveDir(unfinished, backup, ec);
    }
    if (ec) {
        std::error_code ignored;
        fs::remove_all(unfinished, ignored);
        return std::nullopt;
    }
    return backup;
}

std::vector<fs::path> ListBackups(const fs::path &backups_dir)
{
    std::vector<fs::path> backups;
    std::error_code ec;
    for (fs::directory_iterator it{backups_dir, ec}, end; !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec) && it->path().extension() != UNFINISHED) {
            backups.push_back(it->path());
        }
    }
    std::ranges::sort(backups, std::greater{});
    return backups;
}

bool RestoreDir(const fs::path &backup, const fs::path &dir, const fs::path &backups_dir)
{
    std::error_code ec;
    // The folder can be a link to the one of another emulator
    fs::path target = fs::weakly_canonical(dir, ec);
    if (ec || !fs::is_directory(backup, ec)) {
        return false;
    }
    const bool has_data = fs::is_directory(target, ec) && !fs::is_empty(target, ec);
    if (has_data && !BackupDir(target, backups_dir)) {
        return false;
    }

    auto unfinished = target;
    unfinished += UNFINISHED;
    fs::remove_all(unfinished, ec);
    fs::create_directories(target.parent_path(), ec);
    fs::copy(backup, unfinished, fs::copy_options::recursive, ec);
    if (ec || !ReplaceDir(unfinished, target)) {
        fs::remove_all(unfinished, ec);
        return false;
    }
    return true;
}

std::string ReadableBytesSize(u64 size) noexcept {
    std::array<std::string_view, 6> const units{"B", "KB", "MB", "GB", "TB", "PB"};
    u64 const base = 1000;
    if (size == 0)
        return "0 B";
    auto const digit_groups = std::min<u64>(u64(std::log10(size) / std::log10(base)), u64(units.size()));
    return fmt::format("{:.1f} {}", size / std::pow(base, digit_groups), units[digit_groups]);
}

u64 DataDirSize(DataDir dir)
{
    fs::path data_dir = GetDataDir(dir);
    u64 size = 0;

    if (!fs::exists(data_dir))
        return 0;

    for (const auto &entry : fs::recursive_directory_iterator(data_dir)) {
        if (!entry.is_directory()) {
            size += entry.file_size();
        }
    }

    return size;
}

} // namespace FrontendCommon::DataManager
