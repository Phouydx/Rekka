// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "ngx_helper/ngx_helper.h"

namespace {

using Init = unsigned(__cdecl*)(unsigned long long, const wchar_t*, void*, void*, void*, void*, void*,
                                int, const void*);
using Create = unsigned(__cdecl*)(void*, int, void*, void**);
using Evaluate = unsigned(__cdecl*)(void*, const void*, const void*, void*);
using Release = unsigned(__cdecl*)(void*);
// The count of users that are left is not in the public headers, but NVIDIA's libraries write it.
using Shutdown = unsigned(__cdecl*)(void*, int*);

HMODULE module;
Init init_function;
Create create_function;
Evaluate evaluate_function;
Release release_function;
Shutdown shutdown_function;

// The library looks at the return address of a call. The result goes through a volatile so that no
// call becomes a jump, which would leave the address of the caller of this file on the stack.
#define GUARDED_CALL(function, ...)                                                                \
    if (!(function)) {                                                                             \
        return NgxHelper::HELPER_NOT_LOADED;                                                       \
    }                                                                                              \
    volatile unsigned result = NgxHelper::HELPER_CRASHED;                                          \
    __try {                                                                                        \
        result = (function)(__VA_ARGS__);                                                          \
    } __except (EXCEPTION_EXECUTE_HANDLER) {                                                       \
        result = NgxHelper::HELPER_CRASHED;                                                        \
    }                                                                                              \
    return result

void UnloadModel() {
    if (module) {
        FreeLibrary(module);
    }
    module = nullptr;
    init_function = nullptr;
    create_function = nullptr;
    evaluate_function = nullptr;
    release_function = nullptr;
    shutdown_function = nullptr;
}

unsigned LoadModel(const wchar_t* path) {
    if (module) {
        return 0;
    }
    module = LoadLibraryExW(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module) {
        return GetLastError();
    }
    const auto find = [](const char* name) {
        return reinterpret_cast<void*>(GetProcAddress(module, name));
    };
    init_function = reinterpret_cast<Init>(find("NVSDK_NGX_VULKAN_Init_Ext2"));
    create_function = reinterpret_cast<Create>(find("NVSDK_NGX_VULKAN_CreateFeature"));
    evaluate_function = reinterpret_cast<Evaluate>(find("NVSDK_NGX_VULKAN_EvaluateFeature"));
    release_function = reinterpret_cast<Release>(find("NVSDK_NGX_VULKAN_ReleaseFeature"));
    shutdown_function = reinterpret_cast<Shutdown>(find("NVSDK_NGX_VULKAN_Shutdown1"));
    if (init_function && create_function && evaluate_function && release_function &&
        shutdown_function) {
        return 0;
    }
    // Another file can be tried without restarting the program.
    UnloadModel();
    return ERROR_PROC_NOT_FOUND;
}

unsigned InitModel(unsigned long long application, const wchar_t* data_path, void* instance,
                   void* physical_device, void* device, void* get_instance_proc,
                   void* get_device_proc, int version, const void* feature_info) {
    GUARDED_CALL(init_function, application, data_path, instance, physical_device, device,
                 get_instance_proc, get_device_proc, version, feature_info);
}

unsigned CreateModel(void* command_buffer, int feature, void* parameters, void** handle) {
    GUARDED_CALL(create_function, command_buffer, feature, parameters, handle);
}

unsigned EvaluateModel(void* command_buffer, const void* handle, const void* parameters) {
    GUARDED_CALL(evaluate_function, command_buffer, handle, parameters, nullptr);
}

unsigned ReleaseModel(void* handle) {
    GUARDED_CALL(release_function, handle);
}

unsigned ShutdownModel(void* device) {
    int users{};
    GUARDED_CALL(shutdown_function, device, &users);
}

constexpr NgxHelper::Functions FUNCTIONS{
    .load = LoadModel,
    .init = InitModel,
    .create = CreateModel,
    .evaluate = EvaluateModel,
    .release = ReleaseModel,
    .shutdown = ShutdownModel,
    .unload = UnloadModel,
};

} // namespace

extern "C" __declspec(dllexport) const NgxHelper::Functions* EdenRlNgxHelper() {
    return &FUNCTIONS;
}
