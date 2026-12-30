// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "migration_worker.h"

#include <filesystem>
#include <system_error>
#include <vector>

#include "common/fs/path_util.h"
#include "common/fs/user_import.h"

MigrationWorker::MigrationWorker(const Emulator selected_emu_, const bool clear_shader_cache_,
                                 const MigrationStrategy strategy_)
    : QObject(), selected_emu(selected_emu_), clear_shader_cache(clear_shader_cache_),
      strategy(strategy_) {}

void MigrationWorker::process() {
    namespace fs = std::filesystem;
    using namespace Common::FS;

    const auto show = [](fs::path path) {
        path.make_preferred();
        return QString::fromStdU16String(path.u16string());
    };
    const fs::path legacy_user_dir = selected_emu.get_user_dir();
    const fs::path rekka_dir = GetRekkaPath(RekkaPath::RekkaDir);

    std::vector<ImportFolder> folders{{legacy_user_dir, rekka_dir}};
    // On Windows, cache and config are already children of the root directory.
#ifndef _WIN32
    const fs::path config_dir = GetRekkaPath(RekkaPath::ConfigDir);
    const fs::path cache_dir = GetRekkaPath(RekkaPath::CacheDir);
    if (fs::is_directory(selected_emu.get_config_dir())) {
        folders.push_back({selected_emu.get_config_dir(), config_dir});
    }
    if (fs::is_directory(selected_emu.get_cache_dir())) {
        folders.push_back({selected_emu.get_cache_dir(), cache_dir});
    }
#endif

    const auto mode = strategy == MigrationStrategy::Link   ? ImportMode::Link
                      : strategy == MigrationStrategy::Move ? ImportMode::Move
                                                            : ImportMode::Copy;
    const auto result = ImportUserFolders(folders, mode);

    QString kept;
    for (const auto& path : result.kept) {
        kept.append(QStringLiteral("\n") + show(path));
    }
    if (!result.ok) {
        QString text = tr("The data could not be migrated. Close %1 and other programs that may be "
                          "using it, then try again.\n\n%2")
                           .arg(selected_emu.name(), QString::fromLocal8Bit(result.error.c_str()));
        if (!kept.isEmpty()) {
            text.append(tr("\n\nYour earlier Rekka data could not be put back and is here:%1")
                            .arg(kept));
        }
        emit error(text);
        return;
    }

    if (strategy == MigrationStrategy::Link) {
        QString links = show(rekka_dir);
        for (std::size_t i = 1; i < folders.size(); ++i) {
            links.append(QStringLiteral("\n") + show(folders[i].to));
        }
        success_text.append(tr("\n\nNote that your configuration and data will be shared with %1.\n"
                               "If this is not desirable, delete the following links:\n%2")
                                .arg(selected_emu.name(), links));
    } else if (strategy == MigrationStrategy::Copy) {
        success_text.append(tr("\n\nIf you wish to clean up the files which were left in the old "
                               "data location, you can do so by deleting the following directory:\n"
                               "%1")
                                .arg(show(legacy_user_dir)));
    }
    if (!kept.isEmpty()) {
        success_text.append(tr("\n\nThe data Rekka had before was kept here:%1").arg(kept));
    }

    // Delete and re-create shader dir
    if (clear_shader_cache) {
        const fs::path shader_dir = GetRekkaPath(RekkaPath::ShaderDir);
        std::error_code ec; // old shaders are no reason to fail
        fs::remove_all(shader_dir, ec);
        fs::create_directory(shader_dir, ec);
    }

    emit finished(success_text);
}
