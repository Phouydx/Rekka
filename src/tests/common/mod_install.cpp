// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <filesystem>
#include <fstream>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "common/fs/fs_util.h"
#include "common/fs/path_util.h"
#include "frontend_common/data_manager.h"
#include "frontend_common/mod_manager.h"

namespace {

void WriteText(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream{path} << text;
}

std::string ReadText(const std::filesystem::path& path) {
    std::string text;
    std::ifstream{path} >> text;
    return text;
}

} // namespace

TEST_CASE("Mods: A failed install keeps the installed mod", "[common]") {
    constexpr u64 program_id = 0x0100000000001000;
    const auto folder = std::filesystem::temp_directory_path() / "rekka-mod-install-test";
    const auto previous = Common::FS::GetRekkaPath(Common::FS::RekkaPath::LoadDir);
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder / "load");
    Common::FS::SetRekkaPath(Common::FS::RekkaPath::LoadDir, folder / "load");

    const auto source = folder / "source" / "Mod";
    const auto installed = folder / "load" / "0100000000001000" / "Mod" / "romfs" / "file.txt";

    WriteText(source / "romfs" / "file.txt", "first");
    CHECK(FrontendCommon::InstallMod(source, program_id, true) == FrontendCommon::Success);
    CHECK(ReadText(installed) == "first");

    WriteText(source / "romfs" / "file.txt", "second");
    CHECK(FrontendCommon::InstallMod(source, program_id, true) == FrontendCommon::Success);
    CHECK(ReadText(installed) == "second");

    CHECK(FrontendCommon::InstallMod(source, program_id, true, "60/30: FPS \u00e9.") ==
          FrontendCommon::Success);
    CHECK(std::filesystem::exists(folder / "load" / "0100000000001000" / u8"60_30_ FPS \u00e9" /
                                  "romfs" / "file.txt"));
    CHECK(std::filesystem::exists(source));

    CHECK(FrontendCommon::InstallMod(folder / "missing" / "Mod", program_id, true) ==
          FrontendCommon::Failed);
    CHECK(ReadText(installed) == "second");

#ifdef _WIN32
    {
        // A file that is open cannot be moved
        const std::ifstream open_file{installed};
        WriteText(source / "romfs" / "file.txt", "third");
        CHECK(FrontendCommon::InstallMod(source, program_id, true) == FrontendCommon::Failed);
    }
    CHECK(ReadText(installed) == "second");
#endif
    CHECK_FALSE(std::filesystem::exists(folder / "load" / "0100000000001000.installing"));

    Common::FS::SetRekkaPath(Common::FS::RekkaPath::LoadDir, previous);
    std::filesystem::remove_all(folder);
}

TEST_CASE("Mods: Names stay inside the mods folder", "[common]") {
    CHECK(FrontendCommon::ModFolderName("My mod v1.2") == "My mod v1.2");
    CHECK(FrontendCommon::ModFolderName("C:\\Games") == "C__Games");
    CHECK(FrontendCommon::ModFolderName("../..") == ".._");
    CHECK(FrontendCommon::ModFolderName("..").empty());
    CHECK(FrontendCommon::ModFolderName(" . ").empty());
}

TEST_CASE("Data: An import that fails keeps the old data", "[common]") {
    using FrontendCommon::DataManager::ReplaceDir;
    const auto folder = std::filesystem::temp_directory_path() / "rekka-data-import-test";
    std::filesystem::remove_all(folder);
    WriteText(folder / "data" / "save.txt", "old");
    const auto save = folder / "data" / "save.txt";

    CHECK_FALSE(ReplaceDir(folder / "missing", folder / "data"));
    CHECK(ReadText(save) == "old");

#ifdef _WIN32
    WriteText(folder / "new" / "save.txt", "new");
    {
        const std::ifstream open_file{save};
        CHECK_FALSE(ReplaceDir(folder / "new", folder / "data"));
    }
    CHECK(ReadText(save) == "old");
#endif

    WriteText(folder / "new" / "save.txt", "new");
    CHECK(ReplaceDir(folder / "new", folder / "data"));
    CHECK(ReadText(save) == "new");
    CHECK_FALSE(std::filesystem::exists(folder / "data.old"));
    std::filesystem::remove_all(folder);
}

TEST_CASE("Paths: Letters of any language can be turned into text", "[common]") {
    const std::filesystem::path path{u8"C:/Jos\u00e9 \u65e5\u672c/mods"};
    const std::string text = path.string();
    CHECK(text == Common::FS::PathToUTF8String(path));
    CHECK(std::filesystem::path{text} == path);
}

TEST_CASE("Data: Saves can be backed up and restored", "[common]") {
    using namespace FrontendCommon::DataManager;
    const auto folder = std::filesystem::temp_directory_path() / "rekka-save-backup-test";
    std::filesystem::remove_all(folder);
    const auto save = folder / "save";
    const auto backups = folder / "backups";

    CHECK_FALSE(BackupDir(save, backups));
    CHECK(ListBackups(backups).empty());

    WriteText(save / "slot" / "file.txt", "first");
    const auto first = BackupDir(save, backups);
    REQUIRE(first);
    CHECK(ReadText(*first / "slot" / "file.txt") == "first");

    WriteText(save / "slot" / "file.txt", "second");
    WriteText(save / "slot" / "new.txt", "new");
    std::filesystem::create_directories(backups / "half.unfinished");
    REQUIRE(ListBackups(backups).size() == 1);

    REQUIRE(RestoreDir(*first, save, backups));
    CHECK(ReadText(save / "slot" / "file.txt") == "first");
    CHECK_FALSE(std::filesystem::exists(save / "slot" / "new.txt"));

    // What was there before the restore is not lost
    const auto list = ListBackups(backups);
    REQUIRE(list.size() == 2);
    CHECK(ReadText(list[0] / "slot" / "file.txt") == "second");
    CHECK(ReadText(list[1] / "slot" / "file.txt") == "first");

    CHECK_FALSE(RestoreDir(folder / "missing", save, backups));
    CHECK(ReadText(save / "slot" / "file.txt") == "first");
    std::filesystem::remove_all(folder);
}
