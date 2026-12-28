// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

/// The functions of "Rekka.nvngx.dll". Vulkan handles are passed as pointers.
/// All of them return an NGX result, or HELPER_CRASHED when the library crashed.
namespace NgxHelper {

inline constexpr unsigned HELPER_CRASHED = 0xBAD0FFFF;
inline constexpr unsigned HELPER_NOT_LOADED = 0xBAD0FFFE;

struct Functions {
    /// Loads the library at the given path. Returns zero, or a Windows error code.
    unsigned (*load)(const wchar_t* path);
    unsigned (*init)(unsigned long long application, const wchar_t* data_path, void* instance,
                     void* physical_device, void* device, void* get_instance_proc,
                     void* get_device_proc, int version, const void* feature_info);
    unsigned (*create)(void* command_buffer, int feature, void* parameters, void** handle);
    unsigned (*evaluate)(void* command_buffer, const void* handle, const void* parameters);
    unsigned (*release)(void* handle);
    unsigned (*shutdown)(void* device);
    /// Unloads the library, so that its file can be replaced. No device may use it any more.
    void (*unload)();
};

using GetFunctions = const Functions* (*)();
inline constexpr const char* GET_FUNCTIONS_NAME = "EdenRlNgxHelper";

} // namespace NgxHelper
