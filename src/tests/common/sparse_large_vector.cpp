// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#ifdef _WIN32
#include <windows.h>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "common/sparse_large_vector.h"

namespace {
constexpr std::size_t PerPage = Common::HostPageSize / sizeof(u64);

DWORD Protection(const u64* address) {
    MEMORY_BASIC_INFORMATION info{};
    VirtualQuery(address, &info, sizeof(info));
    return info.Protect;
}
} // Anonymous namespace

TEST_CASE("SparseLargeVector: A stray read leaves the next page writable", "[common]") {
    Common::SparseLargeVector<u64> vector(PerPage * 4);
    vector.Set(PerPage, 1);

    // The processor emulation reads the table without asking whether the page is in use
    const volatile u64* const raw = vector.data();
    REQUIRE(raw[PerPage - 1] == 0);

    REQUIRE(Protection(vector.data() + PerPage) == PAGE_READWRITE);
    vector.Set(PerPage + 1, 2);
    REQUIRE(vector[PerPage] == 1);
    REQUIRE(vector[PerPage + 1] == 2);
}

TEST_CASE("SparseLargeVector: A page can be filled after a stray read", "[common]") {
    Common::SparseLargeVector<u64> vector(PerPage * 2);
    const volatile u64* const raw = vector.data();
    REQUIRE(raw[8] == 0);
    vector.Set(8, 3);
    REQUIRE(vector[8] == 3);
    REQUIRE(raw[8] == 3);
}

TEST_CASE("SparseLargeVector: Released memory is no longer looked after", "[common]") {
    Common::SparseLargeVector<u64> vector(PerPage * 16);
    void* const address = const_cast<u64*>(vector.data());
    vector.Release();

    void* const reserved =
        VirtualAlloc(address, Common::HostPageSize, MEM_RESERVE, PAGE_READWRITE);
    REQUIRE(reserved != nullptr);
    const bool unreadable = IsBadReadPtr(reserved, 1) != 0;
    VirtualFree(reserved, 0, MEM_RELEASE);
    REQUIRE(unreadable);
}
#endif
