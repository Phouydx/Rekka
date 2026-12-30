// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "rekka/crash_report.h"

#ifdef _WIN32

#include <algorithm>
#include <csignal>
#include <filesystem>
#include <string>
#include <vector>

#include <windows.h>
// After windows.h
#include <dbghelp.h>

#include "common/fs/path_util.h"

namespace {

constexpr std::size_t MAX_REPORTS = 5;
constexpr DWORD ABORT_CODE = 0xE0524B41;

decltype(&MiniDumpWriteDump) write_dump;
std::wstring dump_dir;

struct Crash {
    EXCEPTION_POINTERS* pointers;
    DWORD thread_id;
};

DWORD WINAPI WriteReport(void* parameter) {
    const auto& crash = *static_cast<const Crash*>(parameter);
    SYSTEMTIME time;
    GetLocalTime(&time);
    wchar_t name[64];
    swprintf_s(name, L"\\rekka-%04d-%02d-%02d-%02d%02d%02d.dmp", time.wYear, time.wMonth, time.wDay,
               time.wHour, time.wMinute, time.wSecond);
    CreateDirectoryW(dump_dir.c_str(), nullptr);
    const HANDLE file = CreateFileW((dump_dir + name).c_str(), GENERIC_WRITE, 0, nullptr,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    MINIDUMP_EXCEPTION_INFORMATION info{crash.thread_id, crash.pointers, FALSE};
    write_dump(GetCurrentProcess(), GetCurrentProcessId(), file,
               static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
               &info, nullptr, nullptr);
    CloseHandle(file);
    return 0;
}

LONG WINAPI OnCrash(EXCEPTION_POINTERS* pointers) {
    // Only the first crash, others follow from it
    static LONG crashed = 0;
    if (InterlockedExchange(&crashed, 1) == 0) {
        // On a thread of its own, because the stack of this one can be used up
        Crash crash{pointers, GetCurrentThreadId()};
        if (const HANDLE thread = CreateThread(nullptr, 0, WriteReport, &crash, 0, nullptr)) {
            WaitForSingleObject(thread, 30000);
            CloseHandle(thread);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void RemoveOldReports() {
    std::error_code ec;
    std::vector<std::filesystem::path> reports;
    for (std::filesystem::directory_iterator it{dump_dir, ec}, end; !ec && it != end;
         it.increment(ec)) {
        if (it->path().extension() == L".dmp" && it->path().filename().wstring().starts_with(L"rekka-")) {
            reports.push_back(it->path());
        }
    }
    std::ranges::sort(reports);
    for (std::size_t i = 0; i + MAX_REPORTS < reports.size(); ++i) {
        std::filesystem::remove(reports[i], ec);
    }
}

} // Anonymous namespace

void InstallCrashReport() {
    const HMODULE library = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (library == nullptr) {
        return;
    }
    write_dump = reinterpret_cast<decltype(write_dump)>(
        reinterpret_cast<void*>(GetProcAddress(library, "MiniDumpWriteDump")));
    if (write_dump == nullptr) {
        return;
    }
    dump_dir = Common::FS::GetRekkaPath(Common::FS::RekkaPath::CrashDumpsDir).wstring();
    RemoveOldReports();
    SetUnhandledExceptionFilter(OnCrash);
    // Uncaught C++ exceptions and failed checks abort, which would not call the filter
    std::signal(SIGABRT,
                [](int) { RaiseException(ABORT_CODE, EXCEPTION_NONCONTINUABLE, 0, nullptr); });
}

#else

void InstallCrashReport() {}

#endif
