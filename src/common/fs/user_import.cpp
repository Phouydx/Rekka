// SPDX-FileCopyrightText: Copyright 2026 Eden-RL Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <exception>
#include <functional>
#include <ranges>
#include <stdexcept>
#include <system_error>

#include "common/fs/fs.h"
#include "common/fs/symlink.h"
#include "common/fs/user_import.h"

namespace Common::FS {
namespace fs = std::filesystem;
namespace {

// Links count as well, wherever they lead.
bool IsPresent(const fs::path& path) {
    std::error_code ec;
    return fs::symlink_status(path, ec).type() != fs::file_type::not_found;
}

fs::path BackupName(const fs::path& folder) {
    for (int i = 1;; ++i) {
        auto name = folder;
        name += i == 1 ? std::string{"-backup"} : "-backup-" + std::to_string(i);
        if (!IsPresent(name))
            return name;
    }
}

} // Anonymous namespace

ImportResult ImportUserFolders(const std::vector<ImportFolder>& folders, ImportMode mode) {
    ImportResult result;
    std::vector<std::function<void(std::error_code&)>> undo;
    try {
        for (const auto& [from, to] : folders) {
            if (!fs::is_directory(from))
                throw std::runtime_error{"The folder to import can't be read"};
            if (IsPresent(to)) {
                const auto backup = BackupName(to);
                MoveDir(to, backup);
                undo.push_back([to, backup](std::error_code& ec) { MoveDir(backup, to, ec); });
                result.kept.push_back(backup);
            }
            fs::create_directories(to.parent_path());
            switch (mode) {
            case ImportMode::Link:
                if (!CreateSymlink(from, to))
                    throw std::runtime_error{"The link could not be created"};
                // Removes the link only, not what it leads to.
                undo.push_back([to](std::error_code& ec) { fs::remove(to, ec); });
                break;
            case ImportMode::Move:
                MoveDir(from, to);
                undo.push_back([from, to](std::error_code& ec) { MoveDir(to, from, ec); });
                break;
            case ImportMode::Copy:
                undo.push_back([to](std::error_code& ec) { fs::remove_all(to, ec); });
                fs::copy(from, to, fs::copy_options::recursive);
                break;
            }
        }
        result.ok = true;
    } catch (const std::exception& e) {
        result.error = e.what();
        for (const auto& step : undo | std::views::reverse) {
            std::error_code ec;
            step(ec);
        }
        // Whatever could not be put back is still under its backup name.
        std::erase_if(result.kept, [](const fs::path& path) { return !IsPresent(path); });
    }
    return result;
}

fs::path MoveToRoot(const fs::path& path, const fs::path& old_root, const fs::path& new_root) {
    fs::path rest;
    for (auto at = path; !at.empty(); at = at.parent_path()) {
        std::error_code ec;
        if (fs::equivalent(at, old_root, ec))
            return rest.empty() ? new_root : new_root / rest;
        if (at == at.parent_path())
            break;
        rest = rest.empty() ? at.filename() : at.filename() / rest;
    }
    return path;
}

} // namespace Common::FS
