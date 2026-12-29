// SPDX-FileCopyrightText: Copyright 2026 Eden-RL Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "common/fs/user_import.h"

using namespace Common::FS;
namespace fs = std::filesystem;

namespace {

struct Folders {
    fs::path root;
    fs::path old_data;
    fs::path data;
    fs::path backup;

    Folders() {
        static std::atomic<int> counter;
        root = fs::temp_directory_path() /
               ("rekka_import_" + std::to_string(std::random_device{}()) + "_" +
                std::to_string(counter++));
        old_data = root / u8"yuzu \u00e9\u4e2d";
        data = root / u8"eden \u00e9\u4e2d";
        backup = root / u8"eden \u00e9\u4e2d-backup";
        Write(old_data / "nand/save.bin", "old");
    }
    ~Folders() {
        std::error_code ec;
        fs::remove(data, ec); // a link has to go before the folder it leads to
        fs::remove_all(root, ec);
    }

    static void Write(const fs::path& path, const std::string& text) {
        fs::create_directories(path.parent_path());
        std::ofstream{path, std::ios::binary} << text;
    }
    static std::string Read(const fs::path& path) {
        std::ifstream file{path, std::ios::binary};
        return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    }
};

} // Anonymous namespace

TEST_CASE("UserImport: data that is already there is kept", "[common]") {
    for (const auto mode : {ImportMode::Copy, ImportMode::Move, ImportMode::Link}) {
        Folders f;
        f.Write(f.data / "nand/save.bin", "new");
        const auto result = ImportUserFolders({{f.old_data, f.data}}, mode);
        INFO(result.error);
        REQUIRE(result.ok);
        CHECK(f.Read(f.data / "nand/save.bin") == "old");
        REQUIRE(result.kept.size() == 1);
        CHECK(result.kept[0] == f.backup);
        CHECK(f.Read(f.backup / "nand/save.bin") == "new");
        CHECK(fs::exists(f.old_data) == (mode != ImportMode::Move));
    }
}

TEST_CASE("UserImport: a program that looks at a file for a moment is waited for", "[common]") {
    Folders f;
    f.Write(f.data / "nand/save.bin", "new");
    std::ifstream file{f.data / "nand/save.bin"};
    std::jthread close{[&file] {
        std::this_thread::sleep_for(std::chrono::milliseconds{300});
        file.close();
    }};
    const auto result = ImportUserFolders({{f.old_data, f.data}}, ImportMode::Copy);
    INFO(result.error);
    REQUIRE(result.ok);
    CHECK(f.Read(f.data / "nand/save.bin") == "old");
}

TEST_CASE("UserImport: an earlier backup is not replaced", "[common]") {
    Folders f;
    f.Write(f.data / "a", "1");
    f.Write(f.backup / "a", "0");
    const auto result = ImportUserFolders({{f.old_data, f.data}}, ImportMode::Copy);
    REQUIRE(result.ok);
    CHECK(f.Read(f.backup / "a") == "0");
    CHECK(f.Read(result.kept.at(0) / "a") == "1");
}

TEST_CASE("UserImport: without data there is nothing to keep", "[common]") {
    Folders f;
    const auto result = ImportUserFolders({{f.old_data, f.data}}, ImportMode::Copy);
    REQUIRE(result.ok);
    CHECK(result.kept.empty());
    CHECK(f.Read(f.data / "nand/save.bin") == "old");
}

TEST_CASE("UserImport: a failure puts everything back", "[common]") {
    for (const auto mode : {ImportMode::Copy, ImportMode::Move, ImportMode::Link}) {
        Folders f;
        f.Write(f.data / "nand/save.bin", "new");
        f.Write(f.root / "cache/a", "cache");
        // The second folder is missing, after the first one has been imported.
        const auto result = ImportUserFolders(
            {{f.old_data, f.data}, {f.root / "missing", f.root / "cache"}}, mode);
        CHECK_FALSE(result.ok);
        CHECK_FALSE(result.error.empty());
        CHECK(result.kept.empty());
        CHECK(f.Read(f.data / "nand/save.bin") == "new");
        CHECK(f.Read(f.old_data / "nand/save.bin") == "old");
        CHECK(f.Read(f.root / "cache/a") == "cache");
        CHECK_FALSE(fs::exists(f.backup));
    }
}

TEST_CASE("UserImport: saved folders follow the import", "[common]") {
    Folders f;
    REQUIRE(ImportUserFolders({{f.old_data, f.data}}, ImportMode::Copy).ok);
    // Settings files have forward slashes only
    const auto nand = fs::path{(f.old_data / "nand").generic_u8string()};
    CHECK(MoveToRoot(nand, f.old_data, f.data) == f.data / "nand");
    CHECK(MoveToRoot(f.old_data, f.old_data, f.data) == f.data);
    CHECK(MoveToRoot(f.old_data / "not there/a", f.old_data, f.data) == f.data / "not there/a");
    CHECK(MoveToRoot(f.root / "games", f.old_data, f.data) == f.root / "games");
    CHECK(MoveToRoot(f.data / "nand", f.old_data, f.data) == f.data / "nand");
    CHECK(MoveToRoot("", f.old_data, f.data).empty());
}

#ifdef _WIN32
TEST_CASE("UserImport: files in use are not lost", "[common]") {
    for (const auto mode : {ImportMode::Copy, ImportMode::Move, ImportMode::Link}) {
        Folders f;
        f.Write(f.data / "nand/save.bin", "new");
        {
            std::ifstream in_use{f.data / "nand/save.bin", std::ios::binary};
            CHECK_FALSE(ImportUserFolders({{f.old_data, f.data}}, mode).ok);
        }
        CHECK(f.Read(f.data / "nand/save.bin") == "new");
        CHECK(f.Read(f.old_data / "nand/save.bin") == "old");
    }
    Folders f;
    f.Write(f.data / "nand/save.bin", "new");
    {
        std::ifstream in_use{f.old_data / "nand/save.bin", std::ios::binary};
        CHECK_FALSE(ImportUserFolders({{f.old_data, f.data}}, ImportMode::Move).ok);
    }
    CHECK(f.Read(f.data / "nand/save.bin") == "new");
    CHECK(f.Read(f.old_data / "nand/save.bin") == "old");
}
#endif
