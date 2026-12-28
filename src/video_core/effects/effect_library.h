// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "common/common_types.h"
#include "video_core/effects/effect_compiler.h"

namespace VideoCore::Effects {

/// "Technique@File.fx", the same spelling ReShade uses in its presets.
struct TechniqueId {
    std::string technique;
    std::string file;

    std::string ToString() const {
        return technique + '@' + file;
    }
    auto operator<=>(const TechniqueId&) const = default;
};

/// What is switched on and how it is tuned. Stored as a ReShade preset file.
struct Preset {
    bool enabled{true};
    bool keep_hud{true};                 ///< Effects leave the interface of the game alone
    std::vector<TechniqueId> techniques; ///< Enabled techniques in drawing order
    Definitions definitions;             ///< Macros for every file
    std::map<std::string, Definitions> file_definitions;
    std::map<std::string, std::map<std::string, std::vector<double>>> values; ///< By file, uniform

    static Preset Parse(std::string_view text);
    std::string Serialize() const;
};

struct GpuTiming {
    TechniqueId id;
    double milliseconds{};
};

/// Effect files, the active preset and live status, shared by the menu and the renderer.
/// Every member function may be called from any thread.
class EffectLibrary {
public:
    static EffectLibrary& Instance();

    explicit EffectLibrary(std::filesystem::path root);

    /// Selects the preset of a game. Zero selects the default preset.
    void SetProgram(u64 program_id);
    u64 ProgramId() const;
    /// Whether the running game has its own preset instead of the default one.
    bool HasGamePreset() const;
    void SetGamePreset(bool own_preset);

    Preset GetPreset() const;
    void SetPreset(Preset preset);
    /// Applies a structural change if the structure revision is still the expected one.
    /// The change runs under the preset lock and must not call this library.
    bool EditPreset(u64 expected_revision, const std::function<void(Preset&)>& change);
    bool LoadPreset(const std::filesystem::path& path);
    /// Also tries again to save the presets of other games. Returns false when one is left.
    bool SavePreset();
    bool ExportPreset(const std::filesystem::path& path) const;
    void SetEnabled(bool enabled);
    void ToggleEnabled();
    void SetKeepHud(bool keep);
    bool KeepsHud() const {
        return keeps_hud.load(std::memory_order_relaxed);
    }
    bool IsActive() const {
        return active.load(std::memory_order_relaxed);
    }
    /// Changes one value without rebuilding the effects.
    void SetValue(const std::string& file, const std::string& uniform, std::vector<double> value);
    void ResetValues(const std::string& file);

    /// Every effect file found, built-in ones first.
    std::vector<std::filesystem::path> Files() const;
    std::optional<std::filesystem::path> FindFile(const std::string& name) const;
    std::filesystem::path FindTexture(const std::string& name) const;
    CompileOptions OptionsFor(const Preset& preset, const std::string& file) const;
    void Rescan();
    /// Reads every file again, for example after a missing texture was added.
    void Reload();
    /// Rebuilds when one of the given files changed since the last call.
    void CheckForChanges(const std::vector<std::filesystem::path>& paths);

    std::filesystem::path UserDirectory() const {
        return root / "shaders";
    }
    /// Where the user puts NVIDIA's neural rendering library.
    std::filesystem::path DlssDirectory() const {
        return root / "dlss";
    }
    std::filesystem::path PresetPath() const;

    /// Increases when the effects have to be rebuilt.
    u64 StructureRevision() const {
        return structure_revision.load(std::memory_order_acquire);
    }
    /// Increases when a value changed.
    u64 ValueRevision() const {
        return value_revision.load(std::memory_order_acquire);
    }

    void ReportMessages(std::string text);
    std::string Messages() const;
    void ReportTimings(std::vector<GpuTiming> timings);
    std::vector<GpuTiming> Timings() const;

private:
    void WriteBuiltinFiles() const;
    std::filesystem::path PresetPathLocked() const;
    void LoadLocked();
    bool SaveLocked();
    void UpdateActiveLocked();

    const std::filesystem::path root;
    mutable std::mutex mutex;
    u64 program_id{};
    bool game_preset{};
    bool dirty{}; ///< The preset has changes that are not in its file
    Preset preset;
    std::map<std::filesystem::path, Preset> unsaved; ///< Could not be written yet
    std::vector<std::filesystem::path> files;
    std::map<std::filesystem::path, std::filesystem::file_time_type> file_times;
    std::string messages;
    std::vector<GpuTiming> timings;
    std::atomic<bool> active{};
    std::atomic<bool> keeps_hud{true};
    std::atomic<u64> structure_revision{1};
    std::atomic<u64> value_revision{1};
};

/// Writes the default or the preset value of a uniform into its place in the uniform buffer.
void StoreUniform(const fx::uniform& uniform, const std::vector<double>* value,
                  std::vector<u8>& storage);
/// The default of a uniform, one number per component.
std::vector<double> DefaultValue(const fx::uniform& uniform);

} // namespace VideoCore::Effects
