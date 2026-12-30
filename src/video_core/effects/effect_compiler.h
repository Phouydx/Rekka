// SPDX-FileCopyrightText: Copyright 2026 Rekka contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <rl_reshadefx/effect_module.hpp>

#include "common/common_types.h"

namespace VideoCore::Effects {

namespace fx = rl_reshadefx::effect;

using Definitions = std::vector<std::pair<std::string, std::string>>;

struct CompileOptions {
    u32 width{1920};
    u32 height{1080};
    u32 vendor_id{};
    u32 device_id{};
    Definitions definitions;
    std::vector<std::filesystem::path> include_paths;
    std::filesystem::path include_root; ///< Nothing outside of this folder is opened, if set
};

/// A ReShade FX file compiled to one SPIR-V module per entry point.
struct CompiledEffect {
    std::filesystem::path path;
    std::string file_name;
    bool valid{};
    std::string messages; ///< Errors and warnings, one per line
    fx::effect_module module;
    std::unordered_map<std::string, std::vector<u32>> spirv;
    std::vector<std::filesystem::path> dependencies; ///< The file itself and all its includes
    Definitions used_definitions; ///< Macros the file reads that a user may override
};

/// Parses one effect file. Without generate_code only the reflection data is filled in.
std::shared_ptr<const CompiledEffect> CompileEffect(const std::filesystem::path& path,
                                                    const CompileOptions& options,
                                                    bool generate_code = true);

/// Annotation helpers, `index` selects a vector component.
const fx::annotation* FindAnnotation(const std::vector<fx::annotation>& list,
                                     std::string_view name);
std::string AnnotationString(const std::vector<fx::annotation>& list, std::string_view name,
                             std::string_view fallback = {});
double AnnotationNumber(const std::vector<fx::annotation>& list, std::string_view name,
                        double fallback = 0.0, size_t index = 0);

/// UTF-8 text of a path, for display and as a key in preset files.
std::string PathToString(const std::filesystem::path& path);

} // namespace VideoCore::Effects
