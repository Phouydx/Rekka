// SPDX-FileCopyrightText: Copyright 2026 Rekka contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <charconv>
#include <cstring>
#include <fstream>
#include <locale>
#include <sstream>

#include <fmt/format.h>

#include "common/fs/path_util.h"
#include "common/logging.h"
#include "video_core/effects/builtin_effects.h"
#include "video_core/effects/effect_library.h"

namespace VideoCore::Effects {

namespace {

constexpr u64 MAX_TEXT_FILE_SIZE = 16 * 1024 * 1024;

std::optional<std::string> ReadText(const std::filesystem::path& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size > MAX_TEXT_FILE_SIZE) {
        return std::nullopt;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    return std::string{std::istreambuf_iterator<char>(file), {}};
}

bool WriteText(const std::filesystem::path& path, std::string_view text) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    // Replace the old file in one step, so that a crash cannot leave half a preset behind.
    auto temporary = path;
    temporary += ".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        file.flush();
        if (!file) {
            return false;
        }
    }
    std::filesystem::rename(temporary, path, ec);
    return !ec;
}

std::string_view Trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

/// Splits at single commas. Two commas in a row stand for one literal comma.
std::vector<std::string> SplitList(std::string_view text) {
    std::vector<std::string> list;
    std::string item;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != ',') {
            item += text[i];
        } else if (i + 1 < text.size() && text[i + 1] == ',') {
            item += ',';
            ++i;
        } else {
            list.emplace_back(Trim(item));
            item.clear();
        }
    }
    if (!Trim(item).empty()) {
        list.emplace_back(Trim(item));
    }
    return list;
}

std::string EscapeCommas(std::string_view text) {
    std::string result;
    for (const char c : text) {
        result += c;
        if (c == ',') {
            result += ',';
        }
    }
    return result;
}

std::optional<double> ParseNumber(const std::string& text) {
    // The stream uses the classic locale, so a comma decimal separator cannot get in the way.
    std::istringstream stream(text);
    stream.imbue(std::locale::classic());
    double value{};
    if (!(stream >> value) || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

Definitions ParseDefinitions(std::string_view text) {
    Definitions result;
    for (const auto& item : SplitList(text)) {
        const auto equals = item.find('=');
        result.emplace_back(item.substr(0, equals),
                            equals == std::string::npos ? "" : item.substr(equals + 1));
    }
    return result;
}

std::string WriteDefinitions(const Definitions& definitions) {
    std::string result;
    for (const auto& [name, value] : definitions) {
        result += (result.empty() ? "" : ",") + EscapeCommas(name + '=' + value);
    }
    return result;
}

bool IsEffectFile(const std::filesystem::path& path) {
    auto extension = PathToString(path.extension());
    std::ranges::transform(extension, extension.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == ".fx";
}

} // Anonymous namespace

Preset Preset::Parse(std::string_view text) {
    Preset result;
    std::string section;
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3);
    }
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = Trim(text.substr(0, end));
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        if (line.empty() || line[0] == ';' || line[0] == '#') {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            section = Trim(line.substr(1, line.size() - 2));
            continue;
        }
        const auto equals = line.find('=');
        if (equals == std::string_view::npos) {
            continue;
        }
        const std::string key{Trim(line.substr(0, equals))};
        const auto value = Trim(line.substr(equals + 1));
        if (key == "PreprocessorDefinitions") {
            (section.empty() ? result.definitions : result.file_definitions[section]) =
                ParseDefinitions(value);
        } else if (section.empty()) {
            if (key == "Enabled") {
                result.enabled = value != "0";
            } else if (key == "KeepInterface") {
                result.keep_hud = value != "0";
            } else if (key == "Techniques") {
                for (const auto& item : SplitList(value)) {
                    const auto at = item.find('@');
                    // Presets from before ReShade 5 do not say which file a technique is in.
                    if (at != std::string::npos) {
                        result.techniques.push_back({item.substr(0, at), item.substr(at + 1)});
                    }
                }
            }
        } else {
            std::vector<double> numbers;
            for (const auto& item : SplitList(value)) {
                const auto number = ParseNumber(item);
                if (!number) {
                    numbers.clear();
                    break;
                }
                numbers.push_back(*number);
            }
            if (!numbers.empty()) {
                result.values[section][key] = std::move(numbers);
            }
        }
    }
    return result;
}

std::string Preset::Serialize() const {
    std::string text =
        fmt::format("Enabled={}\nKeepInterface={}\n", enabled ? 1 : 0, keep_hud ? 1 : 0);
    if (!definitions.empty()) {
        text += "PreprocessorDefinitions=" + WriteDefinitions(definitions) + '\n';
    }
    text += "Techniques=";
    for (size_t i = 0; i < techniques.size(); ++i) {
        text += (i ? "," : "") + EscapeCommas(techniques[i].ToString());
    }
    text += '\n';

    std::map<std::string, std::string> sections;
    for (const auto& [file, list] : file_definitions) {
        if (!list.empty()) {
            sections[file] += "PreprocessorDefinitions=" + WriteDefinitions(list) + '\n';
        }
    }
    for (const auto& [file, uniforms] : values) {
        for (const auto& [name, numbers] : uniforms) {
            auto& section = sections[file];
            section += name + '=';
            for (size_t i = 0; i < numbers.size(); ++i) {
                section += fmt::format("{}{}", i ? "," : "", numbers[i]);
            }
            section += '\n';
        }
    }
    for (const auto& [name, body] : sections) {
        text += fmt::format("\n[{}]\n{}", name, body);
    }
    return text;
}

EffectLibrary& EffectLibrary::Instance() {
    static EffectLibrary library{Common::FS::GetRekkaPath(Common::FS::RekkaPath::RekkaDir) /
                                 "effects"};
    return library;
}

EffectLibrary::EffectLibrary(std::filesystem::path root_) : root{std::move(root_)} {
    WriteBuiltinFiles();
    Rescan();
    std::scoped_lock lock{mutex};
    LoadLocked();
}

void EffectLibrary::WriteBuiltinFiles() const {
    std::error_code ec;
    std::filesystem::create_directories(root / "shaders", ec);
    std::filesystem::create_directories(root / "textures", ec);
    std::filesystem::create_directories(root / "presets", ec);
    std::filesystem::create_directories(DlssDirectory(), ec);
    for (const auto& file : BUILTIN_EFFECTS) {
        const auto path = root / "builtin" / file.name;
        if (ReadText(path) != file.source && !WriteText(path, file.source)) {
            LOG_ERROR(Render, "Could not write the built-in effect {}", file.name);
        }
    }
}

std::filesystem::path EffectLibrary::PresetPathLocked() const {
    return root / "presets" /
           (game_preset ? fmt::format("{:016X}.ini", program_id) : std::string{"default.ini"});
}

std::filesystem::path EffectLibrary::PresetPath() const {
    std::scoped_lock lock{mutex};
    return PresetPathLocked();
}

void EffectLibrary::LoadLocked() {
    const auto path = PresetPathLocked();
    if (const auto it = unsaved.find(path); it != unsaved.end()) {
        preset = it->second;
    } else {
        const auto text = ReadText(path);
        preset = text ? Preset::Parse(*text) : Preset{};
    }
    dirty = false;
    UpdateActiveLocked();
    ++structure_revision;
    ++value_revision;
}

bool EffectLibrary::SaveLocked() {
    if (dirty) {
        unsaved.insert_or_assign(PresetPathLocked(), preset);
        dirty = false;
    }
    std::erase_if(unsaved, [](const auto& entry) {
        return WriteText(entry.first, entry.second.Serialize());
    });
    return unsaved.empty();
}

void EffectLibrary::UpdateActiveLocked() {
    active = preset.enabled && !preset.techniques.empty();
    keeps_hud = preset.keep_hud;
}

void EffectLibrary::SetProgram(u64 program_id_) {
    std::scoped_lock lock{mutex};
    if (program_id == program_id_) {
        return;
    }
    SaveLocked();
    program_id = program_id_;
    std::error_code ec;
    game_preset = program_id != 0;
    game_preset = game_preset && (std::filesystem::exists(PresetPathLocked(), ec) ||
                                  unsaved.contains(PresetPathLocked()));
    LoadLocked();
}

u64 EffectLibrary::ProgramId() const {
    std::scoped_lock lock{mutex};
    return program_id;
}

bool EffectLibrary::HasGamePreset() const {
    std::scoped_lock lock{mutex};
    return game_preset;
}

void EffectLibrary::SetGamePreset(bool own_preset) {
    std::scoped_lock lock{mutex};
    if (program_id == 0 || game_preset == own_preset) {
        return;
    }
    SaveLocked();
    const auto move_unsaved = [this](const std::filesystem::path& from,
                                     const std::filesystem::path& to) {
        auto node = unsaved.extract(from);
        if (node.empty()) {
            return false;
        }
        unsaved.insert_or_assign(to, std::move(node.mapped()));
        return true;
    };
    if (own_preset) {
        game_preset = true;
        auto backup = PresetPathLocked();
        backup += ".off";
        std::error_code ec;
        std::filesystem::rename(backup, PresetPathLocked(), ec);
        if (move_unsaved(backup, PresetPathLocked()) || !ec) {
            // The game had its own settings before.
            LoadLocked();
            return;
        }
        // Start from what is on screen now.
        dirty = true;
        SaveLocked();
        return;
    }
    // Keep the game's settings next to it, in case the user wants them back.
    const auto path = PresetPathLocked();
    auto backup = path;
    backup += ".off";
    std::error_code ec;
    std::filesystem::rename(path, backup, ec);
    move_unsaved(path, backup);
    game_preset = false;
    LoadLocked();
}

Preset EffectLibrary::GetPreset() const {
    std::scoped_lock lock{mutex};
    return preset;
}

void EffectLibrary::SetPreset(Preset new_preset) {
    std::scoped_lock lock{mutex};
    const bool rebuild = new_preset.techniques != preset.techniques ||
                         new_preset.definitions != preset.definitions ||
                         new_preset.file_definitions != preset.file_definitions;
    preset = std::move(new_preset);
    dirty = true;
    UpdateActiveLocked();
    if (rebuild) {
        ++structure_revision;
    }
    ++value_revision;
}

bool EffectLibrary::EditPreset(u64 expected_revision, const std::function<void(Preset&)>& change) {
    std::scoped_lock lock{mutex};
    if (structure_revision.load(std::memory_order_relaxed) != expected_revision) {
        return false;
    }
    auto next = preset;
    change(next);
    preset = std::move(next);
    dirty = true;
    UpdateActiveLocked();
    ++structure_revision;
    ++value_revision;
    return true;
}

bool EffectLibrary::LoadPreset(const std::filesystem::path& path) {
    const auto text = ReadText(path);
    if (!text) {
        return false;
    }
    SetPreset(Preset::Parse(*text));
    return true;
}

bool EffectLibrary::SavePreset() {
    std::scoped_lock lock{mutex};
    return SaveLocked();
}

bool EffectLibrary::ExportPreset(const std::filesystem::path& path) const {
    std::scoped_lock lock{mutex};
    return WriteText(path, preset.Serialize());
}

void EffectLibrary::SetKeepHud(bool keep) {
    std::scoped_lock lock{mutex};
    preset.keep_hud = keep;
    dirty = true;
    UpdateActiveLocked();
}

void EffectLibrary::SetEnabled(bool enabled) {
    std::scoped_lock lock{mutex};
    preset.enabled = enabled;
    dirty = true;
    UpdateActiveLocked();
}

void EffectLibrary::ToggleEnabled() {
    std::scoped_lock lock{mutex};
    preset.enabled = !preset.enabled;
    dirty = true;
    UpdateActiveLocked();
}

void EffectLibrary::SetValue(const std::string& file, const std::string& uniform,
                             std::vector<double> value) {
    std::scoped_lock lock{mutex};
    preset.values[file][uniform] = std::move(value);
    dirty = true;
    ++value_revision;
}

void EffectLibrary::ResetValues(const std::string& file) {
    std::scoped_lock lock{mutex};
    preset.values.erase(file);
    if (preset.file_definitions.erase(file) != 0) {
        ++structure_revision;
    }
    dirty = true;
    ++value_revision;
}

std::vector<std::filesystem::path> EffectLibrary::Files() const {
    std::scoped_lock lock{mutex};
    return files;
}

std::optional<std::filesystem::path> EffectLibrary::FindFile(const std::string& name) const {
    std::scoped_lock lock{mutex};
    const auto it = std::ranges::find_if(
        files, [&](const auto& path) { return PathToString(path.filename()) == name; });
    return it != files.end() ? std::optional{*it} : std::nullopt;
}

std::filesystem::path EffectLibrary::FindTexture(const std::string& name) const {
    const std::filesystem::path relative{std::u8string{name.begin(), name.end()}};
    // An effect may only read below the effects directory.
    if (relative.empty() || relative.is_absolute() || relative.has_root_name() ||
        std::ranges::find(relative, "..") != relative.end()) {
        return {};
    }
    std::error_code ec;
    for (const char* directory : {"textures", "shaders"}) {
        const auto direct = root / directory / relative;
        if (std::filesystem::is_regular_file(direct, ec)) {
            return direct;
        }
        // Shader packs are often unpacked into a folder of their own.
        for (std::filesystem::recursive_directory_iterator it{root / directory, ec}, end;
             !ec && it != end; it.increment(ec)) {
            if (it->path().filename() == relative.filename() && it->is_regular_file(ec)) {
                return it->path();
            }
        }
    }
    return {};
}

CompileOptions EffectLibrary::OptionsFor(const Preset& source, const std::string& file) const {
    CompileOptions options;
    options.definitions = source.definitions;
    if (const auto it = source.file_definitions.find(file); it != source.file_definitions.end()) {
        options.definitions.insert(options.definitions.end(), it->second.begin(), it->second.end());
    }
    options.include_root = root;
    options.include_paths = {root / "shaders", root / "builtin"};
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it{root / "shaders", ec}, end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_directory(ec)) {
            options.include_paths.push_back(it->path());
        }
    }
    return options;
}

void EffectLibrary::Rescan() {
    std::vector<std::filesystem::path> found;
    std::map<std::filesystem::path, std::filesystem::file_time_type> times;
    const auto remember = [&](const std::filesystem::path& path) {
        std::error_code time_error;
        const auto time = std::filesystem::last_write_time(path, time_error);
        if (!time_error) {
            times[path] = time;
        }
    };
    std::error_code ec;
    for (const auto& file : BUILTIN_EFFECTS) {
        const auto path = root / "builtin" / file.name;
        remember(path);
        if (IsEffectFile(file.name)) {
            found.push_back(path);
        }
    }
    std::vector<std::filesystem::path> user;
    for (std::filesystem::recursive_directory_iterator it{root / "shaders", ec}, end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec)) {
            remember(it->path());
            if (IsEffectFile(it->path())) {
                user.push_back(it->path());
            }
        }
    }
    std::ranges::sort(user);
    found.insert(found.end(), user.begin(), user.end());

    std::scoped_lock lock{mutex};
    // The next compile reads these files, so a time from before that misses no change.
    for (const auto& [path, time] : times) {
        file_times.try_emplace(path, time);
    }
    if (files != found) {
        files = std::move(found);
        ++structure_revision;
    }
}

void EffectLibrary::Reload() {
    Rescan();
    // Keep revision changes under the preset lock, or an atomic preset edit could miss one.
    std::scoped_lock lock{mutex};
    ++structure_revision;
}

void EffectLibrary::CheckForChanges(const std::vector<std::filesystem::path>& paths) {
    std::scoped_lock lock{mutex};
    bool changed = false;
    for (const auto& path : paths) {
        std::error_code ec;
        const auto time = std::filesystem::last_write_time(path, ec);
        if (ec) {
            continue;
        }
        const auto [it, inserted] = file_times.try_emplace(path, time);
        if (inserted) {
            // Without a baseline, this first stamp may already be newer than what was compiled.
            changed = true;
        } else if (it->second != time) {
            it->second = time;
            changed = true;
        }
    }
    if (changed) {
        ++structure_revision;
    }
}

void EffectLibrary::ReportMessages(std::string text) {
    std::scoped_lock lock{mutex};
    messages = std::move(text);
}

std::string EffectLibrary::Messages() const {
    std::scoped_lock lock{mutex};
    return messages;
}

void EffectLibrary::ReportTimings(std::vector<GpuTiming> new_timings) {
    std::scoped_lock lock{mutex};
    timings = std::move(new_timings);
}

std::vector<GpuTiming> EffectLibrary::Timings() const {
    std::scoped_lock lock{mutex};
    return timings;
}

std::vector<double> DefaultValue(const fx::uniform& uniform) {
    std::vector<double> result(uniform.type.components());
    if (!uniform.has_initializer_value) {
        return result;
    }
    for (size_t i = 0; i < result.size(); ++i) {
        const auto& value = uniform.initializer_value;
        result[i] = uniform.type.is_floating_point() ? static_cast<double>(value.as_float[i])
                    : uniform.type.is_signed()       ? static_cast<double>(value.as_int[i])
                                                     : static_cast<double>(value.as_uint[i]);
    }
    return result;
}

void StoreUniform(const fx::uniform& uniform, const std::vector<double>* value,
                  std::vector<u8>& storage) {
    if (!uniform.type.is_numeric()) {
        return;
    }
    const auto write = [&](size_t offset, double number) {
        u32 bits{};
        if (uniform.type.is_floating_point()) {
            const float converted = static_cast<float>(number);
            std::memcpy(&bits, &converted, sizeof(bits));
        } else if (uniform.type.is_boolean()) {
            bits = number != 0.0 ? 1 : 0;
        } else if (uniform.type.is_signed()) {
            bits =
                static_cast<u32>(static_cast<s32>(std::clamp(number, -2147483648.0, 2147483647.0)));
        } else {
            bits = static_cast<u32>(std::clamp(number, 0.0, 4294967295.0));
        }
        if (offset + sizeof(bits) <= storage.size()) {
            std::memcpy(storage.data() + offset, &bits, sizeof(bits));
        }
    };
    // std140 rules: array elements and matrix rows start at a multiple of 16 bytes.
    const auto store = [&](size_t base, const std::vector<double>& numbers) {
        const u32 columns = uniform.type.is_matrix() ? uniform.type.cols : uniform.type.rows;
        for (size_t i = 0; i < numbers.size() && i < uniform.type.components(); ++i) {
            write(base + (i / columns) * 16 + (i % columns) * 4, numbers[i]);
        }
    };
    if (!uniform.type.is_array()) {
        const auto fallback = DefaultValue(uniform);
        store(uniform.offset,
              value && value->size() == uniform.type.components() ? *value : fallback);
        return;
    }
    const size_t length = uniform.type.array_length;
    const size_t components = uniform.type.components();
    const bool use_value = value && value->size() == length * components;
    if (!uniform.has_initializer_value && !use_value) {
        return;
    }
    fx::uniform element = uniform;
    element.type.array_length = 0;
    const auto& data = uniform.initializer_value.array_data;
    const size_t count = use_value ? length : (std::min)(data.size(), length);
    const size_t stride = 16 * (uniform.type.is_matrix() ? uniform.type.rows : 1);
    for (size_t i = 0; i < count; ++i) {
        std::vector<double> numbers;
        if (use_value) {
            // Presets store arrays flat, one element after another, like the initializer constants.
            numbers.reserve(components);
            for (size_t part = 0; part < components; ++part) {
                numbers.push_back((*value)[i * components + part]);
            }
        } else {
            element.initializer_value = data[i];
            numbers = DefaultValue(element);
        }
        store(uniform.offset + i * stride, numbers);
    }
}

} // namespace VideoCore::Effects
