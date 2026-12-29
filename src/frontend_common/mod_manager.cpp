// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <fmt/format.h>
#include "common/fs/fs.h"
#include "common/fs/fs_types.h"
#include "common/logging.h"
#include "frontend_common/data_manager.h"
#include "mod_manager.h"

namespace FrontendCommon {

// TODO: Handle cases where the folder appears to contain multiple mods.
std::vector<std::filesystem::path> GetModFolder(const std::string& root) {
    std::vector<std::filesystem::path> paths;

    auto callback = [&paths](const std::filesystem::directory_entry& entry) -> bool {
        const auto name = entry.path().filename().string();
        static const std::array<std::string, 5> valid_names = {"exefs",
                                                               "romfs",
                                                               "romfs_ext",
                                                               "cheats",
                                                               "romfslite"};

        if (std::ranges::find(valid_names, name) != valid_names.end()) {
            const auto parent = entry.path().parent_path();
            if (std::ranges::find(paths, parent) == paths.end()) {
                paths.emplace_back(parent);
            }
        }

        return true;
    };

    Common::FS::IterateDirEntriesRecursively(root, callback, Common::FS::DirEntryFilter::Directory);

    return paths;
}

std::string ModFolderName(std::string name) {
    std::ranges::replace_if(
        name,
        [](char c) {
            return static_cast<unsigned char>(c) < 0x20 ||
                   std::string_view{"<>:\"/\\|?*"}.find(c) != std::string_view::npos;
        },
        '_');
    // Windows drops these at the end
    name.erase(name.find_last_not_of(". ") + 1);
    return name;
}

ModInstallResult InstallMod(const std::filesystem::path& path, const u64 program_id,
                            const bool copy, const std::string& name) {
    const auto program_id_string = fmt::format("{:016X}", program_id);
    const auto folder_name = ModFolderName(name);
    const auto mod_name = folder_name.empty()
                              ? path.filename()
                              : std::filesystem::path{Common::FS::ToU8String(folder_name)};
    const auto mod_dir =
        DataManager::GetDataDir(DataManager::DataDir::Mods) / program_id_string / mod_name;

    // Copy next to the mods folder first and set the installed mod aside, so that it is still
    // there when a step fails
    auto temp_dir = mod_dir.parent_path();
    temp_dir += ".installing";
    const auto new_dir = temp_dir / "new";
    const auto old_dir = temp_dir / "old";
    std::error_code ignored;

    try {
        std::filesystem::remove_all(temp_dir);
        std::filesystem::create_directories(temp_dir);
        std::filesystem::create_directories(mod_dir.parent_path());
        std::filesystem::copy(path, new_dir, std::filesystem::copy_options::recursive);
        if (std::filesystem::exists(mod_dir)) {
            std::filesystem::rename(mod_dir, old_dir);
        }
        std::filesystem::rename(new_dir, mod_dir);
        std::filesystem::remove_all(temp_dir, ignored);
        if (!copy)
            std::filesystem::remove_all(path);
    } catch (std::exception& e) {
        LOG_ERROR(Frontend, "Mod install failed with message {}", e.what());
        if (std::filesystem::exists(old_dir, ignored) && !std::filesystem::exists(mod_dir, ignored)) {
            std::filesystem::rename(old_dir, mod_dir, ignored);
        }
        // Only when the installed mod is back in its place
        if (!std::filesystem::exists(old_dir, ignored)) {
            std::filesystem::remove_all(temp_dir, ignored);
        }
        return Failed;
    }

    LOG_INFO(Frontend, "Copied mod from {} to {}", path.string(), mod_dir.string());

    return Success;
}

} // namespace FrontendCommon
