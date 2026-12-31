// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/types.h>
#endif

constexpr char IS_CHILD_ENV_VAR[] = "REKKA_IS_CHILD";
constexpr char STARTUP_CHECK_ENV_VAR[] = "REKKA_DO_STARTUP_CHECKS";
constexpr char ENV_VAR_ENABLED_TEXT[] = "ON";

void CheckVulkan();
bool CheckEnvVars(bool* is_child);

/// Tries in another process whether Vulkan starts, because a broken driver may crash. It runs
/// beside this one until the answer is needed.
class VulkanCheck {
public:
    VulkanCheck(const char* arg0, bool perform);
    ~VulkanCheck();
    VulkanCheck(const VulkanCheck&) = delete;
    VulkanCheck& operator=(const VulkanCheck&) = delete;

    /// Waits for the end of the check.
    bool IsBroken();

private:
    bool running = false;
    bool broken = false;
#ifdef _WIN32
    PROCESS_INFORMATION process_info{};
#else
    pid_t pid = -1;
#endif
};

#ifdef _WIN32
bool SpawnChild(const char* arg0, PROCESS_INFORMATION* pi, int flags);
#else
pid_t SpawnChild(const char* arg0);
#endif
