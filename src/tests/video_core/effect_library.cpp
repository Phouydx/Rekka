// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "video_core/effects/effect_library.h"

using namespace VideoCore::Effects;

namespace {

struct TemporaryDirectory {
    TemporaryDirectory() {
        static std::atomic<int> counter{};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = std::filesystem::temp_directory_path() /
               ("eden-rl-effects-" + std::to_string(stamp) + '-' + std::to_string(counter++));
        std::filesystem::create_directories(path);
    }
    ~TemporaryDirectory() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    std::filesystem::path path;
};

void Write(const std::filesystem::path& path, std::string_view text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream{path, std::ios::binary} << text;
}

float FloatAt(const std::vector<u8>& data, size_t offset) {
    float value;
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
}

} // Anonymous namespace

TEST_CASE("Effects: a ReShade preset can be read", "[video_core]") {
    const auto preset = Preset::Parse("\xEF\xBB\xBFPreprocessorDefinitions=QUALITY=2,MODE=A,,B\r\n"
                                      "Techniques=Second@B.fx,First@A.fx\r\n"
                                      "TechniqueSorting=First@A.fx,Second@B.fx\r\n\r\n"
                                      "[A.fx]\r\nTint=0.500000,1.000000,-2\r\nBad=abc\r\n"
                                      "PreprocessorDefinitions=LOCAL=1\r\n");
    REQUIRE(preset.enabled);
    REQUIRE(preset.techniques == std::vector<TechniqueId>{{"Second", "B.fx"}, {"First", "A.fx"}});
    REQUIRE(preset.definitions == Definitions{{"QUALITY", "2"}, {"MODE", "A,B"}});
    REQUIRE(preset.file_definitions.at("A.fx") == Definitions{{"LOCAL", "1"}});
    REQUIRE(preset.values.at("A.fx").at("Tint") == std::vector<double>{0.5, 1.0, -2.0});
    REQUIRE(!preset.values.at("A.fx").contains("Bad"));
}

TEST_CASE("Effects: a preset survives saving and loading", "[video_core]") {
    Preset preset;
    preset.enabled = false;
    preset.techniques = {{"One", "A.fx"}, {"Two", "Folder, with comma.fx"}};
    preset.definitions = {{"X", "float2(1,2)"}};
    preset.file_definitions["A.fx"] = {{"Y", "3"}};
    preset.values["A.fx"]["Value"] = {0.1, 1e-7, 123456.789};
    const auto copy = Preset::Parse(preset.Serialize());
    REQUIRE(copy.enabled == preset.enabled);
    REQUIRE(copy.techniques == preset.techniques);
    REQUIRE(copy.definitions == preset.definitions);
    REQUIRE(copy.file_definitions == preset.file_definitions);
    REQUIRE(copy.values == preset.values);
}

TEST_CASE("Effects: every built-in effect compiles", "[video_core]") {
    const TemporaryDirectory directory;
    const EffectLibrary library{directory.path};
    const auto files = library.Files();
    REQUIRE(files.size() >= 6);
    for (const auto& file : files) {
        const auto name = PathToString(file.filename());
        const auto effect = CompileEffect(file, library.OptionsFor({}, name));
        INFO(name << '\n' << effect->messages);
        REQUIRE(effect->valid);
        REQUIRE(effect->messages.empty());
        REQUIRE(!effect->module.techniques.empty());
        for (const auto& technique : effect->module.techniques) {
            REQUIRE(!AnnotationString(technique.annotations, "ui_label").empty());
        }
        for (const auto& [entry_point, code] : effect->spirv) {
            REQUIRE(code.size() > 5);
            REQUIRE(code[0] == 0x07230203);
        }
    }
}

TEST_CASE("Effects: errors name the file and do not throw", "[video_core]") {
    const TemporaryDirectory directory;
    const auto path = directory.path / "Broken.fx";
    Write(path, "float4 PS() : SV_Target { return missing; }\n");
    const auto broken = CompileEffect(path, {});
    REQUIRE(!broken->valid);
    REQUIRE(broken->messages.find("Broken.fx") != std::string::npos);
    REQUIRE(!CompileEffect(directory.path / "Absent.fx", {})->valid);
}

TEST_CASE("Effects: games can have their own preset", "[video_core]") {
    const TemporaryDirectory directory;
    EffectLibrary library{directory.path};
    Preset preset;
    preset.techniques = {{"RL_Sharpen", "RL_Sharpen.fx"}};
    library.SetPreset(preset);
    REQUIRE(library.IsActive());
    REQUIRE(library.SavePreset());

    library.SetProgram(0x0100F2C0115B6000);
    REQUIRE(!library.HasGamePreset());
    REQUIRE(library.GetPreset().techniques == preset.techniques);

    library.SetGamePreset(true);
    library.SetPreset({});
    REQUIRE(!library.IsActive());
    REQUIRE(library.SavePreset());

    library.SetProgram(0x01006A800016E000);
    REQUIRE(library.GetPreset().techniques == preset.techniques);
    library.SetProgram(0x0100F2C0115B6000);
    REQUIRE(library.HasGamePreset());
    REQUIRE(library.GetPreset().techniques.empty());
    library.SetGamePreset(false);
    REQUIRE(library.GetPreset().techniques == preset.techniques);
}

TEST_CASE("Effects: a failed save is not lost when the game changes", "[video_core]") {
    const TemporaryDirectory directory;
    EffectLibrary library{directory.path};
    const std::vector<TechniqueId> first{{"RL_Sharpen", "RL_Sharpen.fx"}};
    const std::vector<TechniqueId> second{{"RL_Bloom", "RL_Bloom.fx"}};
    const auto use = [&](const std::vector<TechniqueId>& techniques) {
        Preset preset;
        preset.techniques = techniques;
        library.SetPreset(preset);
    };
    // Nothing can be written while a file is in the place of the folder.
    const auto folder = directory.path / "presets";
    const auto moved = directory.path / "presets-moved";
    const auto block = [&] {
        std::filesystem::rename(folder, moved);
        Write(folder, "");
    };
    const auto unblock = [&] {
        std::filesystem::remove(folder);
        std::filesystem::rename(moved, folder);
    };

    library.SetProgram(1);
    library.SetGamePreset(true);
    REQUIRE(library.SavePreset());
    block();
    use(first);
    REQUIRE(!library.SavePreset());
    library.SetProgram(2);
    REQUIRE(library.GetPreset().techniques.empty());
    library.SetGamePreset(true);
    use(second);
    library.SetProgram(1);
    REQUIRE(library.HasGamePreset());
    REQUIRE(library.GetPreset().techniques == first);
    // Switching the game's own preset off and on keeps it as well.
    library.SetGamePreset(false);
    REQUIRE(library.GetPreset().techniques.empty());
    library.SetGamePreset(true);
    REQUIRE(library.GetPreset().techniques == first);

    unblock();
    REQUIRE(library.SavePreset());
    EffectLibrary next{directory.path};
    next.SetProgram(1);
    REQUIRE(next.GetPreset().techniques == first);
    next.SetProgram(2);
    REQUIRE(next.GetPreset().techniques == second);
}

TEST_CASE("Effects: a preset edit rejects an old structure revision", "[video_core]") {
    const TemporaryDirectory directory;
    EffectLibrary library{directory.path};
    const auto revision = library.StructureRevision();
    REQUIRE(library.EditPreset(revision, [](Preset& preset) {
        preset.techniques = {{"RL_Sharpen", "RL_Sharpen.fx"}};
    }));
    const auto edited = library.StructureRevision();
    REQUIRE(edited != revision);

    bool stale_ran = false;
    REQUIRE(!library.EditPreset(revision, [&](Preset& preset) {
        stale_ran = true;
        preset.techniques.clear();
    }));
    REQUIRE(!stale_ran);
    REQUIRE(library.GetPreset().techniques ==
            std::vector<TechniqueId>{{"RL_Sharpen", "RL_Sharpen.fx"}});
}

TEST_CASE("Effects: a first file check cannot miss an earlier change", "[video_core]") {
    const TemporaryDirectory directory;
    const auto path = directory.path / "shaders/Watched.fx";
    Write(path, "float4 VS() : SV_Position { return 0; }\n"
                "float4 PS() : SV_Target { return 0; }\n"
                "technique T { pass { VertexShader = VS; PixelShader = PS; } }\n");
    EffectLibrary library{directory.path};
    const auto revision = library.StructureRevision();

    Write(path, "// changed\n"
                "float4 VS() : SV_Position { return 0; }\n"
                "float4 PS() : SV_Target { return 0; }\n"
                "technique T { pass { VertexShader = VS; PixelShader = PS; } }\n");
    const auto stamp = std::chrono::time_point_cast<std::filesystem::file_time_type::duration>(
        std::filesystem::last_write_time(path) + std::chrono::seconds(2));
    std::filesystem::last_write_time(path, stamp);
    library.CheckForChanges({path});
    const auto changed = library.StructureRevision();
    REQUIRE(changed != revision);

    library.CheckForChanges({path});
    REQUIRE(library.StructureRevision() == changed);
}

TEST_CASE("Effects: a file definition beats the same global one", "[video_core]") {
    const TemporaryDirectory directory;
    const EffectLibrary library{directory.path};
    const auto path = directory.path / "shaders/Local.fx";
    Write(path, "uniform float Value = OPTION;\n"
                "float4 VS() : SV_Position { return 0; }\n"
                "float4 PS() : SV_Target { return Value; }\n"
                "technique T { pass { VertexShader = VS; PixelShader = PS; } }\n");
    Preset preset;
    preset.definitions = {{"OPTION", "1"}};
    preset.file_definitions["Local.fx"] = {{"OPTION", "2"}};
    const auto effect = CompileEffect(path, library.OptionsFor(preset, "Local.fx"));
    INFO(effect->messages);
    REQUIRE(effect->valid);

    const auto uniform = std::ranges::find(effect->module.uniforms, "Value", &fx::uniform::name);
    REQUIRE(uniform != effect->module.uniforms.end());
    REQUIRE(DefaultValue(*uniform) == std::vector<double>{2.0});
}

TEST_CASE("Effects: a value change does not rebuild anything", "[video_core]") {
    const TemporaryDirectory directory;
    EffectLibrary library{directory.path};
    const auto structure = library.StructureRevision();
    const auto values = library.ValueRevision();
    library.SetValue("RL_Sharpen.fx", "Strength", {0.9});
    REQUIRE(library.StructureRevision() == structure);
    REQUIRE(library.ValueRevision() != values);
}

TEST_CASE("Effects: textures cannot come from outside the folder", "[video_core]") {
    const TemporaryDirectory directory;
    Write(directory.path / "secret.png", "x");
    EffectLibrary library{directory.path / "effects"};
    Write(directory.path / "effects/textures/pack/lut.png", "x");
    REQUIRE(library.FindTexture("lut.png").filename() == "lut.png");
    REQUIRE(library.FindTexture("../../secret.png").empty());
    REQUIRE(library.FindTexture((directory.path / "secret.png").string()).empty());
    REQUIRE(library.FindTexture("").empty());
}

TEST_CASE("Effects: uniforms are laid out like the shader expects", "[video_core]") {
    const TemporaryDirectory directory;
    const auto path = directory.path / "Uniforms.fx";
    Write(path, "uniform float A = 1.5;\n"
                "uniform float3 B = float3(1, 2, 3);\n"
                "uniform bool C = true;\n"
                "uniform int D = -4;\n"
                "uniform float2 E[2] = { float2(5, 6), float2(7, 8) };\n"
                "float4 VS() : SV_Position { return A + B.x + C + D + E[1].x; }\n"
                "float4 PS() : SV_Target { return A; }\n"
                "technique T { pass { VertexShader = VS; PixelShader = PS; } }\n");
    const auto effect = CompileEffect(path, {});
    INFO(effect->messages);
    REQUIRE(effect->valid);
    std::vector<u8> data(effect->module.total_uniform_size);
    const auto offset = [&](std::string_view name) -> size_t {
        for (const auto& uniform : effect->module.uniforms) {
            if (uniform.name == name) {
                return uniform.offset;
            }
        }
        FAIL();
        return 0;
    };
    for (const auto& uniform : effect->module.uniforms) {
        StoreUniform(uniform, nullptr, data);
    }
    REQUIRE(FloatAt(data, offset("A")) == 1.5f);
    REQUIRE(FloatAt(data, offset("B") + 8) == 3.0f);
    REQUIRE(data[offset("C")] == 1);
    s32 integer;
    std::memcpy(&integer, data.data() + offset("D"), sizeof(integer));
    REQUIRE(integer == -4);
    REQUIRE(FloatAt(data, offset("E") + 4) == 6.0f);
    REQUIRE(FloatAt(data, offset("E") + 16) == 7.0f);

    const auto array = std::ranges::find(effect->module.uniforms, "E", &fx::uniform::name);
    REQUIRE(array != effect->module.uniforms.end());
    const std::vector<double> replacement{9.0, 10.0, 11.0, 12.0};
    StoreUniform(*array, &replacement, data);
    REQUIRE(FloatAt(data, offset("E")) == 9.0f);
    REQUIRE(FloatAt(data, offset("E") + 4) == 10.0f);
    REQUIRE(FloatAt(data, offset("E") + 16) == 11.0f);
    REQUIRE(FloatAt(data, offset("E") + 20) == 12.0f);

    const std::vector<double> wrong_size{1.0, 2.0};
    StoreUniform(effect->module.uniforms[0], &wrong_size, data);
    REQUIRE(FloatAt(data, offset("A")) == 1.5f);
}
