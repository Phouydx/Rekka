// SPDX-FileCopyrightText: Copyright 2026 Rekka contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstring>

#include <rl_reshadefx/effect_codegen.hpp>
#include <rl_reshadefx/effect_parser.hpp>
#include <rl_reshadefx/effect_preprocessor.hpp>

#include "video_core/effects/effect_compiler.h"

namespace VideoCore::Effects {

namespace {

// The version that effects may test for, the one the bundled compiler comes from.
constexpr const char* RESHADE_VERSION = "60500";

constexpr const char* COMPATIBILITY_MACROS =
    "#define tex2Doffset(s, coords, offset) tex2D(s, coords, offset)\n"
    "#define tex2Dlodoffset(s, coords, offset) tex2Dlod(s, coords, offset)\n"
    "#define tex2Dgather(s, t, c) tex2Dgather##c(s, t)\n"
    "#define tex2Dgatheroffset(s, t, o, c) tex2Dgather##c(s, t, o)\n"
    "#define tex2Dgather0 tex2DgatherR\n"
    "#define tex2Dgather1 tex2DgatherG\n"
    "#define tex2Dgather2 tex2DgatherB\n"
    "#define tex2Dgather3 tex2DgatherA\n";

bool IsUserDefinition(const std::string& name) {
    return name.size() >= 8 && name[0] != '_' && !name.starts_with("BUFFER_") &&
           !name.starts_with("RESHADE_") && name.find("INCLUDE_") == std::string::npos;
}

} // Anonymous namespace

std::string PathToString(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

namespace {

/// Finds what the language allows but the renderer cannot create.
bool CheckResources(CompiledEffect& effect) {
    constexpr u32 MAX_SIZE = 16384;
    constexpr u32 MAX_DEPTH = 2048;
    bool valid = true;
    for (const auto& texture : effect.module.textures) {
        if (texture.semantic.empty() &&
            (texture.width == 0 || texture.width > MAX_SIZE || texture.height == 0 ||
             texture.height > MAX_SIZE || texture.depth == 0 || texture.depth > MAX_DEPTH)) {
            effect.messages += "error: the texture " + texture.name + " has an impossible size\n";
            valid = false;
        }
        if (!texture.semantic.empty() && (texture.storage_access || texture.render_target)) {
            effect.messages += "error: " + texture.name + " can only be read\n";
            valid = false;
        }
    }
    return valid;
}

void Compile(CompiledEffect& effect, const std::filesystem::path& path,
             const CompileOptions& options, bool generate_code) {
    rl_reshadefx::preprocessor pp;
    pp.add_macro_definition("__RESHADE__", RESHADE_VERSION);
    pp.add_macro_definition("__RESHADE_PERMUTATION__", "0");
    pp.add_macro_definition("__RESHADE_PERFORMANCE_MODE__", "0");
    pp.add_macro_definition("__VENDOR__", std::to_string(options.vendor_id));
    pp.add_macro_definition("__DEVICE__", std::to_string(options.device_id));
    pp.add_macro_definition("__RENDERER__", std::to_string(0x20000));
    pp.add_macro_definition("__APPLICATION__", "0");
    pp.add_macro_definition("BUFFER_WIDTH", std::to_string(options.width));
    pp.add_macro_definition("BUFFER_HEIGHT", std::to_string(options.height));
    pp.add_macro_definition("BUFFER_RCP_WIDTH", "(1.0 / BUFFER_WIDTH)");
    pp.add_macro_definition("BUFFER_RCP_HEIGHT", "(1.0 / BUFFER_HEIGHT)");
    pp.add_macro_definition("BUFFER_COLOR_SPACE", "1");   // sRGB
    pp.add_macro_definition("BUFFER_COLOR_FORMAT", "28"); // R8G8B8A8_UNORM
    pp.add_macro_definition("BUFFER_COLOR_BIT_DEPTH", "8");
    // The preprocessor keeps the first macro it is given. OptionsFor puts file definitions
    // after global ones, so feed the list backwards to let the file win.
    for (auto definition = options.definitions.rbegin(); definition != options.definitions.rend();
         ++definition) {
        const auto& [name, value] = *definition;
        if (!name.empty()) {
            pp.add_macro_definition(name, value.empty() ? "1" : value);
        }
    }
    pp.add_include_path(path.parent_path());
    for (const auto& include_path : options.include_paths) {
        pp.add_include_path(include_path);
    }
    pp.set_include_root(options.include_root);
    pp.append_string(COMPATIBILITY_MACROS);

    const bool preprocessed = pp.append_file(path);
    effect.messages = pp.errors();
    effect.dependencies = pp.included_files();
    effect.dependencies.push_back(path);
    if (!preprocessed) {
        return;
    }
    for (const auto& definition : pp.used_macro_definitions()) {
        if (IsUserDefinition(definition.first)) {
            effect.used_definitions.push_back(definition);
        }
    }
    std::ranges::sort(effect.used_definitions);

    rl_reshadefx::parser parser;
    // The effects follow the Direct3D convention with Y pointing up, so flip it for Vulkan.
    parser.set_codegen_spirv(true, false, false, false, true);
    const bool parsed = parser.parse(pp.output());
    effect.messages += parser.errors();
    const std::unique_ptr<rl_reshadefx::codegen> codegen{parser.output_release()};
    effect.module = codegen->module();
    if (!parsed || !CheckResources(effect)) {
        return;
    }

    if (generate_code) {
        for (const auto& entry_point : effect.module.entry_points) {
            std::string code, assembly, errors;
            if (!codegen->assemble_code_for_entry_point(entry_point.first, code, assembly,
                                                        errors) ||
                code.empty() || code.size() % sizeof(u32) != 0) {
                effect.messages += "error: no code for " + entry_point.first + '\n' + errors;
                return;
            }
            std::vector<u32> words(code.size() / sizeof(u32));
            std::memcpy(words.data(), code.data(), code.size());
            effect.spirv.emplace(entry_point.first, std::move(words));
        }
    }
    effect.valid = true;
}

} // Anonymous namespace

std::shared_ptr<const CompiledEffect> CompileEffect(const std::filesystem::path& path,
                                                    const CompileOptions& options,
                                                    bool generate_code) {
    auto effect = std::make_shared<CompiledEffect>();
    effect->path = path;
    effect->file_name = PathToString(path.filename());
    try {
        Compile(*effect, path, options, generate_code);
    } catch (const std::exception& exception) {
        // For example a file name that is not valid UTF-8. Must not take the emulator down.
        effect->messages += std::string{"error: "} + exception.what() + '\n';
        effect->valid = false;
    }
    return effect;
}

const fx::annotation* FindAnnotation(const std::vector<fx::annotation>& list,
                                     std::string_view name) {
    const auto it = std::ranges::find(list, name, &fx::annotation::name);
    return it != list.end() ? &*it : nullptr;
}

std::string AnnotationString(const std::vector<fx::annotation>& list, std::string_view name,
                             std::string_view fallback) {
    const auto* annotation = FindAnnotation(list, name);
    return std::string{annotation ? std::string_view{annotation->value.string_data} : fallback};
}

double AnnotationNumber(const std::vector<fx::annotation>& list, std::string_view name,
                        double fallback, size_t index) {
    const auto* annotation = FindAnnotation(list, name);
    if (!annotation || !annotation->type.is_numeric()) {
        return fallback;
    }
    // A scalar applies to every component.
    index = (std::min<size_t>)(index, annotation->type.components() - 1);
    if (annotation->type.is_floating_point()) {
        return annotation->value.as_float[index];
    }
    if (annotation->type.is_signed()) {
        return annotation->value.as_int[index];
    }
    return annotation->value.as_uint[index];
}

} // namespace VideoCore::Effects
