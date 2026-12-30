// SPDX-License-Identifier: GPL-3.0-or-later
//
// Rekka.exe — single-file CPU-dispatching launcher for Rekka, an Eden fork.
//
// Both core binaries (Zen 4/5 and x86-64-v3) are embedded inside this executable as
// deflate-compressed resources. On launch the launcher:
//   1. reads the CPU's actual features through CPUID (plus OS xsave state),
//   2. reads [Core] cpu_core_selection from qt-config.ini (0 auto / 1 zen4 / 2 compatible),
//   3. picks the best core the machine can run,
//   4. inflates that core into a cache folder (only the one needed, only when missing or
//      outdated), and
//   5. starts it with the original command line, propagating the exit code.
//
// Shortcuts made by Eden-RL v1.0.0 and the first Rekka builds start an unpacked core directly. The
// launcher replaces those old cores with links to itself (RetireOldCores), and a launcher started
// under such a name only passes the call on (ForwardOldShortcut).
//
// Build with tools\fork\build-launcher.ps1 — the payloads are compressed and embedded by
// that script. The launcher itself must be built without any -march flags: it has to run
// on every x64 CPU, because picking the right core is its job.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <intrin.h>
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <new>
#include <string>

#include "payload_info.h"

// zlib inflate of one compressed payload, implemented in inflate-help.cpp
bool InflateAll(const unsigned char* src, size_t src_len, unsigned char* dst, size_t dst_len);

namespace {

struct CpuFeatures {
    bool avx2 = false;
    bool zen4 = false;
};

bool HasOsAvxSupport() {
    int regs[4]{};
    __cpuid(regs, 1);
    const bool xsave = (regs[2] & (1 << 26)) != 0;
    const bool osxsave = (regs[2] & (1 << 27)) != 0;
    const bool avx = (regs[2] & (1 << 28)) != 0;
    if (!xsave || !osxsave || !avx) {
        return false;
    }
    const unsigned long long xcr0 = _xgetbv(0);
    return (xcr0 & 0x6) == 0x6; // SSE + AVX state enabled by the OS
}

bool HasOsAvx512Support() {
    const unsigned long long xcr0 = _xgetbv(0);
    return (xcr0 & 0xE0) == 0xE0; // opmask, ZMM_Hi256, Hi16_ZMM enabled by the OS
}

CpuFeatures DetectCpu() {
    CpuFeatures out{};

    int r1[4]{};
    __cpuid(r1, 1);
    const int ecx1 = r1[2];
    const bool sse42 = (ecx1 & (1 << 20)) != 0;
    const bool popcnt = (ecx1 & (1 << 23)) != 0;
    const bool fma = (ecx1 & (1 << 12)) != 0;
    const bool f16c = (ecx1 & (1 << 29)) != 0;
    const bool movbe = (ecx1 & (1 << 22)) != 0;
    const bool aes = (ecx1 & (1 << 25)) != 0;

    int rx[4]{};
    __cpuid(rx, 0x80000001);
    const bool lzcnt = (rx[2] & (1 << 5)) != 0;

    int r7[4]{};
    __cpuidex(r7, 7, 0);
    const int ebx7 = r7[1];
    const int ecx7 = r7[2];
    const bool bmi1 = (ebx7 & (1 << 3)) != 0;
    const bool bmi2 = (ebx7 & (1 << 8)) != 0;
    const bool avx2 = (ebx7 & (1 << 5)) != 0;

    // x86-64-v3: AVX2, BMI1/2, FMA, F16C, LZCNT, MOVBE, POPCNT (plus SSE4.2 family)
    out.avx2 = sse42 && popcnt && fma && f16c && movbe && lzcnt && bmi1 && bmi2 && avx2 &&
               HasOsAvxSupport();

    if (!out.avx2) {
        return out;
    }

    // znver4 additions: AES, SHA, GFNI, VAES, VPCLMULQDQ, and the AVX-512 suite
    const bool avx512f = (ebx7 & (1 << 16)) != 0;
    const bool avx512dq = (ebx7 & (1 << 17)) != 0;
    const bool avx512ifma = (ebx7 & (1 << 21)) != 0;
    const bool avx512cd = (ebx7 & (1 << 28)) != 0;
    const bool sha = (ebx7 & (1 << 29)) != 0;
    const bool avx512bw = (ebx7 & (1 << 30)) != 0;
    const bool avx512vl = (ebx7 & (1 << 31)) != 0;

    const bool avx512vbmi = (ecx7 & (1 << 1)) != 0;
    const bool avx512vbmi2 = (ecx7 & (1 << 6)) != 0;
    const bool gfni = (ecx7 & (1 << 8)) != 0;
    const bool vaes = (ecx7 & (1 << 9)) != 0;
    const bool vpclmulqdq = (ecx7 & (1 << 10)) != 0;
    const bool avx512vnni = (ecx7 & (1 << 11)) != 0;
    const bool avx512bitalg = (ecx7 & (1 << 12)) != 0;
    const bool avx512vpopcntdq = (ecx7 & (1 << 14)) != 0;

    int r71[4]{};
    __cpuidex(r71, 7, 1);
    const bool avx512bf16 = (r71[0] & (1 << 5)) != 0;

    out.zen4 = aes && sha && gfni && vaes && vpclmulqdq && avx512f && avx512dq && avx512ifma &&
               avx512cd && avx512bw && avx512vl && avx512vbmi && avx512vbmi2 && avx512vnni &&
               avx512bitalg && avx512vpopcntdq && avx512bf16 && HasOsAvx512Support();
    return out;
}

std::wstring SelfPath() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

std::wstring ParentDir(const std::wstring& path) {
    const size_t slash = path.find_last_of(L'\\');
    return slash == std::wstring::npos ? std::wstring(L".") : path.substr(0, slash);
}

std::wstring FileName(const std::wstring& path) {
    return path.substr(path.find_last_of(L'\\') + 1);
}

std::wstring SelfDir() {
    return ParentDir(SelfPath());
}

// Parses [Core] cpu_core_selection out of one qt-config.ini.
// 0 auto / 1 zen4 / 2 compatible. Missing file or key means no override.
int ParseForcedMode(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        return -1;
    }
    bool in_core = false;
    int mode = -1;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '[') {
            in_core = strncmp(line, "[Core]", 6) == 0;
            continue;
        }
        if (in_core && strncmp(line, "cpu_core_selection=", 19) == 0) {
            const int v = atoi(line + 19);
            if (v >= 0 && v <= 2) {
                mode = v;
            }
            break;
        }
    }
    fclose(f);
    return mode;
}

bool IsDirectory(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool IsFile(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// Must pick the same data folder as the core does (Reinitialize in src/common/fs/path_util.cpp):
// "user" inside the cache folder, then "user" next to this exe, then %APPDATA%\eden.
std::wstring UserDir(const std::wstring& dir, const std::wstring& cache_dir) {
    if (IsDirectory(cache_dir + L"\\user")) {
        return cache_dir + L"\\user";
    }
    // The core only looks here when its cache folder is inside the install folder.
    if (cache_dir.compare(0, dir.size() + 1, dir + L"\\") == 0 && IsDirectory(dir + L"\\user")) {
        return dir + L"\\user";
    }
    wchar_t appdata[MAX_PATH]{};
    const DWORD len = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return L"";
    }
    return std::wstring(appdata) + L"\\eden";
}

// A missing file or key means auto.
int ReadForcedMode(const std::wstring& dir, const std::wstring& cache_dir) {
    const int mode = ParseForcedMode(UserDir(dir, cache_dir) + L"\\config\\qt-config.ini");
    return mode < 0 ? 0 : mode;
}

[[noreturn, maybe_unused]] void Fatal(const wchar_t* msg) {
#ifdef REKKA_LAUNCHER_NO_DIALOG // for unattended tests
    fwprintf(stderr, L"%ls\n", msg);
    fflush(stderr);
#else
    MessageBoxW(nullptr, msg, L"Rekka", MB_ICONERROR | MB_OK);
#endif
    ExitProcess(1);
}

// ---------------------------------------------------------------------------
// Payload extraction
// ---------------------------------------------------------------------------

struct Payload {
    const wchar_t* resource_name;
    const wchar_t* file_name;
    const char* stamp; // content hash prefix, from payload_info.h
    unsigned long long plain_size;
};

// Instances built from the generated payload_info.h constants.
const Payload ZEN4_PAYLOAD{L"ZEN4CORE", L"rekka-zen4.exe", ZEN4_STAMP, ZEN4_PLAIN_SIZE};
const Payload V3_PAYLOAD{L"V3CORE", L"rekka-v3.exe", V3_STAMP, V3_PLAIN_SIZE};

// Reads the compressed resource into memory; caller frees with delete[].
unsigned char* LoadResource(const wchar_t* name, size_t& out_size) {
    HMODULE self = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(self, name, RT_RCDATA);
    if (!res) {
        return nullptr;
    }
    HGLOBAL mem = LoadResource(self, res);
    if (!mem) {
        return nullptr;
    }
    void* ptr = LockResource(mem);
    const DWORD size = SizeofResource(self, res);
    if (!ptr || size == 0) {
        return nullptr;
    }
    unsigned char* copy = new unsigned char[size];
    memcpy(copy, ptr, size);
    out_size = size;
    return copy;
}

bool WriteFileBytes(const std::wstring& path, const unsigned char* data, size_t len) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    DWORD written = 0;
    const bool ok = WriteFile(h, data, static_cast<DWORD>(len), &written, nullptr) &&
                    written == len;
    CloseHandle(h);
    return ok;
}

// Extracts the payload to cache_dir if the exe or its stamp is missing/outdated.
// Returns the full path of the extracted exe, or empty on failure.
std::wstring EnsureExtracted(const Payload& payload, const std::wstring& cache_dir) {
    const std::wstring exe = cache_dir + L"\\" + payload.file_name;
    // Legacy stamps may describe a fallback exe rather than the canonical file.
    const std::wstring stamp_path = exe + L".stamp-v2";

    // Fresh enough? The stamp file holds the payload hash prefix.
    bool fresh = false;
    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    if (GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &attrs) &&
        !(attrs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
        ((static_cast<unsigned long long>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow) ==
            payload.plain_size) {
        if (FILE* f = _wfopen(stamp_path.c_str(), L"rb")) {
            char buf[64]{};
            const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            fclose(f);
            fresh = n > 0 && strncmp(buf, payload.stamp, strlen(payload.stamp)) == 0;
        }
    }
    if (fresh) {
        return exe;
    }

    size_t packed_size = 0;
    unsigned char* packed = LoadResource(payload.resource_name, packed_size);
    if (!packed) {
        return L"";
    }
    unsigned char* plain = new (std::nothrow) unsigned char[payload.plain_size];
    bool ok = plain != nullptr &&
              InflateAll(packed, packed_size, plain, static_cast<size_t>(payload.plain_size));
    delete[] packed;
    if (!ok) {
        delete[] plain;
        return L"";
    }

    CreateDirectoryW(cache_dir.c_str(), nullptr);

    // Write to a temp name, then move over the target so a crash mid-write never leaves
    // a truncated exe behind. If the target is locked by a running instance, fall back to
    // a unique name — better a duplicate than a failure.
    const std::wstring pid = std::to_wstring(GetCurrentProcessId());
    const std::wstring tmp = exe + L".new." + pid;
    ok = WriteFileBytes(tmp, plain, static_cast<size_t>(payload.plain_size));
    delete[] plain;
    if (!ok) {
        return L"";
    }
    if (!MoveFileExW(tmp.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const std::wstring alt = exe + L"." + pid + L".exe";
        if (MoveFileExW(tmp.c_str(), alt.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            return alt;
        }
        DeleteFileW(tmp.c_str());
        return L"";
    }

    if (FILE* f = _wfopen(stamp_path.c_str(), L"wb")) {
        fwrite(payload.stamp, 1, strlen(payload.stamp), f);
        fclose(f);
    }
    return exe;
}

// Cache location: next to the exe when writable (portable), else %LOCALAPPDATA%.
std::wstring CacheDir(const std::wstring& self_dir) {
    // Keep using the folder Eden-RL v1.0.0 made, if there is one: it may hold a portable "user"
    // folder, and game shortcuts made by v1.0.0 start the core inside it.
    const std::wstring old = self_dir + L"\\.eden-rl-bin";
    const std::wstring beside = IsDirectory(old) ? old : self_dir + L"\\.rekka-bin";
    CreateDirectoryW(beside.c_str(), nullptr);
    const std::wstring probe = beside + L"\\~w";
    if (FILE* f = _wfopen(probe.c_str(), L"wb")) {
        fclose(f);
        DeleteFileW(probe.c_str());
        return beside;
    }
    wchar_t local[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) > 0) {
        return std::wstring(local) + L"\\rekka-bin";
    }
    return beside; // hopeless either way, but try
}

bool IsCompanionFile(const wchar_t* name) {
    if (!name || wcscmp(name, L".") == 0 || wcscmp(name, L"..") == 0) {
        return false;
    }
    const wchar_t* ext = wcsrchr(name, L'.');
    if (!ext) {
        return false;
    }
    return _wcsicmp(ext, L".dll") == 0 || _wcsicmp(ext, L".json") == 0 ||
           _wcsicmp(ext, L".yml") == 0 || _wcsicmp(ext, L".yaml") == 0 ||
           _wcsicmp(ext, L".addon64") == 0 || _wcsicmp(ext, L".ini") == 0;
}

bool SameFileOnDisk(const std::wstring& a, const std::wstring& b) {
    HANDLE ha = CreateFileW(a.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (ha == INVALID_HANDLE_VALUE) {
        return false;
    }
    HANDLE hb = CreateFileW(b.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hb == INVALID_HANDLE_VALUE) {
        CloseHandle(ha);
        return false;
    }
    BY_HANDLE_FILE_INFORMATION ia{};
    BY_HANDLE_FILE_INFORMATION ib{};
    const bool same = GetFileInformationByHandle(ha, &ia) && GetFileInformationByHandle(hb, &ib) &&
                      ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber &&
                      ia.nFileIndexHigh == ib.nFileIndexHigh && ia.nFileIndexLow == ib.nFileIndexLow;
    CloseHandle(hb);
    CloseHandle(ha);
    return same;
}

// Same size and write time, which CopyFileW keeps.
bool SameCopy(const std::wstring& a, const std::wstring& b) {
    WIN32_FILE_ATTRIBUTE_DATA ia{};
    WIN32_FILE_ATTRIBUTE_DATA ib{};
    return GetFileAttributesExW(a.c_str(), GetFileExInfoStandard, &ia) &&
           GetFileAttributesExW(b.c_str(), GetFileExInfoStandard, &ib) &&
           ia.nFileSizeHigh == ib.nFileSizeHigh && ia.nFileSizeLow == ib.nFileSizeLow &&
           CompareFileTime(&ia.ftLastWriteTime, &ib.ftLastWriteTime) == 0;
}

void SyncCompanionFiles(const std::wstring& src_dir, const std::wstring& dst_dir) {
    if (_wcsicmp(src_dir.c_str(), dst_dir.c_str()) == 0) {
        return;
    }

    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW((dst_dir + L"\\*").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 || !IsCompanionFile(fd.cFileName)) {
                continue;
            }
            const std::wstring name(fd.cFileName);
            if (GetFileAttributesW((src_dir + L"\\" + name).c_str()) == INVALID_FILE_ATTRIBUTES) {
                DeleteFileW((dst_dir + L"\\" + name).c_str());
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }

    find = FindFirstFileW((src_dir + L"\\*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 || !IsCompanionFile(fd.cFileName)) {
            continue;
        }
        const std::wstring name(fd.cFileName);
        const std::wstring src = src_dir + L"\\" + name;
        const std::wstring dst = dst_dir + L"\\" + name;
        if (SameFileOnDisk(src, dst)) {
            continue;
        }
        const bool same_drive = src.size() >= 2 && dst.size() >= 2 &&
                                src[1] == L':' && dst[1] == L':' &&
                                _wcsnicmp(src.c_str(), dst.c_str(), 2) == 0;
        if (same_drive) {
            if (GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES) {
                DeleteFileW(dst.c_str());
            }
            if (CreateHardLinkW(dst.c_str(), src.c_str(), nullptr)) {
                continue;
            }
        }

        if (!SameCopy(src, dst)) {
            CopyFileW(src.c_str(), dst.c_str(), FALSE);
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
}

// ---------------------------------------------------------------------------
// Game shortcuts made by older versions
// ---------------------------------------------------------------------------

// Holds the full path of the launcher, as UTF-16, next to the links that replace old cores.
constexpr const wchar_t* LAUNCHER_NOTE = L"\\rekka-launcher.path";
// Set while a call is passed on, so that a launcher that itself has an old name can't loop.
constexpr const wchar_t* FORWARDED = L"REKKA_FORWARDED";

// eden-zen4.exe, eden-v3.exe, and eden-zen4.exe.<pid>.exe, which older launchers wrote when the
// core was in use.
bool IsOldCoreName(const std::wstring& name) {
    for (const wchar_t* core : {L"eden-zen4.exe", L"eden-v3.exe"}) {
        const size_t len = wcslen(core);
        if (_wcsnicmp(name.c_str(), core, len) != 0) {
            continue;
        }
        if (name.size() == len || (name.size() > len + 4 && name[len] == L'.' &&
                                   _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0)) {
            return true;
        }
    }
    return false;
}

std::wstring ReadLauncherNote(const std::wstring& cache_dir) {
    wchar_t path[MAX_PATH]{};
    if (FILE* f = _wfopen((cache_dir + LAUNCHER_NOTE).c_str(), L"rb")) {
        const size_t n = fread(path, sizeof(wchar_t), MAX_PATH - 1, f);
        fclose(f);
        path[n] = L'\0';
    }
    return path;
}

// Our own arguments, without the program name.
std::wstring Arguments() {
    const wchar_t* args = GetCommandLineW();
    if (args[0] == L'"') {
        args = wcschr(args + 1, L'"');
        return args ? args + 1 : L"";
    }
    args = wcschr(args, L' ');
    return args ? args : L"";
}

// If an old shortcut started us in place of an old core, starts the real launcher with the same
// arguments and exits. Must run before CacheDir: we are inside the cache folder then.
void ForwardOldShortcut() {
    const std::wstring self = SelfPath();
    if (!IsOldCoreName(FileName(self)) || GetEnvironmentVariableW(FORWARDED, nullptr, 0) != 0) {
        return;
    }
    const std::wstring dir = ParentDir(self);
    const std::wstring note = ReadLauncherNote(dir);
    // The install folder may have been copied elsewhere, so look next to the cache folder first.
    std::wstring launcher =
        ParentDir(dir) + L"\\" + (note.empty() ? std::wstring(L"Rekka.exe") : FileName(note));
    if (!IsFile(launcher)) {
        if (note.empty()) {
            return; // not one of our links: somebody gave the launcher an old name
        }
        launcher = note;
    }
    if (!IsFile(launcher)) {
        Fatal(L"This shortcut was made by an older version, and Rekka.exe is no longer where it "
              L"was.\nStart Rekka.exe from its new folder and create the shortcut again.");
    }
    std::wstring cmdline = L"\"" + launcher + L"\"" + Arguments();
    SetEnvironmentVariableW(FORWARDED, L"1");
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(launcher.c_str(), &cmdline[0], nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                        &si, &pi)) {
        Fatal(L"Failed to start Rekka.");
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    ExitProcess(0);
}

// Replaces cores unpacked by older versions with links to this launcher. A core that is still
// running can't be replaced; it is left alone until the next start.
void RetireOldCores(const std::wstring& cache_dir, const std::wstring& self) {
    std::wstring names[16];
    size_t count = 0;
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW((cache_dir + L"\\eden-*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && IsOldCoreName(fd.cFileName)) {
            names[count++] = fd.cFileName;
        }
    } while (count < 16 && FindNextFileW(find, &fd));
    FindClose(find);

    // The note comes first: a link without it could not find its way back.
    if (count == 0 ||
        (ReadLauncherNote(cache_dir) != self &&
         !WriteFileBytes(cache_dir + LAUNCHER_NOTE,
                         reinterpret_cast<const unsigned char*>(self.c_str()),
                         self.size() * sizeof(wchar_t)))) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        const std::wstring old = cache_dir + L"\\" + names[i];
        if (!SameFileOnDisk(self, old) && !SameCopy(self, old)) {
            const std::wstring tmp = old + L".new." + std::to_wstring(GetCurrentProcessId());
            if ((!CreateHardLinkW(tmp.c_str(), self.c_str(), nullptr) &&
                 !CopyFileW(self.c_str(), tmp.c_str(), FALSE)) ||
                !MoveFileExW(tmp.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                DeleteFileW(tmp.c_str());
                continue;
            }
        }
        DeleteFileW((old + L".stamp").c_str());
        DeleteFileW((old + L".stamp-v2").c_str());
    }
}

// All places where an older version may have unpacked its core for this install.
void RetireAllOldCores(const std::wstring& dir, const std::wstring& cache_dir,
                       const std::wstring& self) {
    RetireOldCores(dir + L"\\.eden-rl-bin", self);
    RetireOldCores(dir + L"\\.rekka-bin", self);
    if (_wcsicmp(ParentDir(cache_dir).c_str(), dir.c_str()) != 0) {
        // The install folder is read-only; v1.0.0 used another folder in %LOCALAPPDATA% then.
        RetireOldCores(cache_dir, self);
        RetireOldCores(ParentDir(cache_dir) + L"\\eden-rl\\bin", self);
    }
}

} // namespace

#ifdef TEST_MAIN
#include <cstdio>
int main(int argc, char** argv) {
    if (argc == 4 && strcmp(argv[1], "--test-sync") == 0) {
        wchar_t src[MAX_PATH]{}, dst[MAX_PATH]{};
        if (!MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, src, MAX_PATH) ||
            !MultiByteToWideChar(CP_UTF8, 0, argv[3], -1, dst, MAX_PATH)) return 2;
        SyncCompanionFiles(src, dst);
        puts("synced");
        return 0;
    }
    (void)&ZEN4_PAYLOAD; (void)&V3_PAYLOAD; (void)&EnsureExtracted; (void)&CacheDir;
    (void)&ForwardOldShortcut; (void)&RetireAllOldCores;
    const CpuFeatures cpu = DetectCpu();
    printf("avx2-path: %s\nzen4-path: %s\nforced-mode: %d\n", cpu.avx2 ? "yes" : "no",
           cpu.zen4 ? "yes" : "no", ReadForcedMode(SelfDir(), CacheDir(SelfDir())));
    return 0;
}
#endif

#ifndef TEST_MAIN
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    ForwardOldShortcut();
    SetEnvironmentVariableW(FORWARDED, nullptr); // the core must not hand it to programs it starts

    const std::wstring dir = SelfDir();
    const CpuFeatures cpu = DetectCpu();
    const std::wstring cache = CacheDir(dir);
    const int mode = ReadForcedMode(dir, cache);

    bool use_zen4 = false;
    switch (mode) {
    case 1:
        use_zen4 = true; // forced by the user — honored unconditionally
        break;
    case 2:
        use_zen4 = false;
        break;
    default:
        use_zen4 = cpu.zen4;
        break;
    }

    if (!cpu.avx2 && !use_zen4) {
        Fatal(L"This CPU does not support AVX2, which Rekka requires.\n"
              L"Please use upstream Eden instead.");
    }

    const Payload& payload = use_zen4 ? ZEN4_PAYLOAD : V3_PAYLOAD;
    const std::wstring exe = EnsureExtracted(payload, cache);
    if (exe.empty()) {
        Fatal(L"Rekka could not unpack its emulator core.\n"
              L"Check that the drive is not full and the folder is writable.");
    }
    SyncCompanionFiles(dir, cache);

    // Pass our command line through, swapping the executable name for the core binary.
    std::wstring cmdline = L"\"" + exe + L"\"" + Arguments();

    const std::wstring self = SelfPath();
    RetireAllOldCores(dir, cache, self);
    // Tells the core which program to point game shortcuts at (GetRekkaCommand).
    SetEnvironmentVariableW(L"REKKA_LAUNCHER", self.c_str());

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // Companion files are synced into cache so exe-dir DLL side-loading beats System32
    // under SafeDllSearchMode; lpCurrentDirectory stays dir so relative paths and logs
    // resolve in the launcher's folder.
    if (!CreateProcessW(exe.c_str(), &cmdline[0], nullptr, nullptr, TRUE, 0, nullptr,
                        dir.c_str(), &si, &pi)) {
        Fatal(L"Failed to start Rekka.");
    }
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
}
#endif
