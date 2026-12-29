// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <filesystem>
#include <fstream>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "common/fs/path_util.h"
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
    const auto previous = Common::FS::GetEdenPath(Common::FS::EdenPath::LoadDir);
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder / "load");
    Common::FS::SetEdenPath(Common::FS::EdenPath::LoadDir, folder / "load");

    const auto source = folder / "source" / "Mod";
    const auto installed = folder / "load" / "0100000000001000" / "Mod" / "romfs" / "file.txt";

    WriteText(source / "romfs" / "file.txt", "first");
    CHECK(FrontendCommon::InstallMod(source, program_id, true) == FrontendCommon::Success);
    CHECK(ReadText(installed) == "first");

    WriteText(source / "romfs" / "file.txt", "second");
    CHECK(FrontendCommon::InstallMod(source, program_id, true) == FrontendCommon::Success);
    CHECK(ReadText(installed) == "second");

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

    Common::FS::SetEdenPath(Common::FS::EdenPath::LoadDir, previous);
    std::filesystem::remove_all(folder);
}
