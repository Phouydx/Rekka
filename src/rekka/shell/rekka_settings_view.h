// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <string>
#include <vector>
#include <QWidget>
#include "qt_common/util/vk.h"

namespace Core {
class System;
}

namespace InputCommon {
class InputSubsystem;
}

class HotkeyRegistry;

namespace ConfigurationShared {
class Builder;
}

class ConfigureApplets;
class ConfigureAudio;
class ConfigureCpu;
class ConfigureDebugTab;
class ConfigureFilesystem;
class ConfigureGeneral;
class ConfigureGraphics;
class ConfigureGraphicsAdvanced;
class ConfigureGraphicsExtensions;
class ConfigureHotkeys;
class ConfigureInput;
class ConfigureNetwork;
class ConfigureProfileManager;
class ConfigureSystem;
class ConfigureUi;
class ConfigureWeb;

class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTabWidget;

namespace RekkaUI {
class ToggleSwitch;
class SegmentedControl;

class FlowBackground;

class SettingsView : public QWidget {
    Q_OBJECT

public:
    explicit SettingsView(Core::System& system, HotkeyRegistry& registry,
                          InputCommon::InputSubsystem* input_subsystem,
                          std::vector<VkDeviceInfo::Record>& vk_device_records,
                          QWidget* parent = nullptr);
    ~SettingsView() override;

    void SetFlow(FlowBackground* flow);

    void SyncFromSettings();
    void ApplyAllChanges();
    void SetCategoryIndex(int index);
    int CurrentCategory() const {
        return current_category;
    }

signals:
    void SettingsApplied();
    void ThemeChanged();
    void ExternalContentDirsChanged();
    void LanguageChanged(const QString& locale);

private:
    void BuildNavColumn();
    void BuildContentStack();
    QWidget* BuildPerformancePage();
    void EnsureLegacyPageBuilt(int index);
    void UpdateNavButton(int index);
    void OnPerformanceChanged();
    void OnFrameGenerationToggled(bool checked);
    void OnFrameGenerationModeChanged(int index);
    void OnTargetFpsChanged(int value);
    void RefreshPerformanceVisibility();
    void ApplyPerformanceToSettings();
    void ApplyLegacyTabs();
    /// Saves what was changed on the open page and removes the page, so that the next one starts
    /// with the values of that moment. Several pages show the same settings.
    void CommitOpenPage();
    bool IsRuntimeLocked() const;
    void RebuildPerformanceFilter();

    Core::System& system;
    HotkeyRegistry& registry;
    InputCommon::InputSubsystem* input_subsystem;
    std::vector<VkDeviceInfo::Record>& vk_device_records;

    bool syncing = false;

    QFrame* nav_column = nullptr;
    QLineEdit* search_input = nullptr;
    std::vector<QPushButton*> category_buttons;
    int current_category = 0;

    QStackedWidget* content_stack = nullptr;
    QWidget* performance_page = nullptr;

    RekkaUI::SegmentedControl* profile_segmented = nullptr;
    RekkaUI::ToggleSwitch* frame_gen_switch = nullptr;
    QComboBox* frame_gen_mode_combo = nullptr;
    QSpinBox* target_fps_spin = nullptr;
    QComboBox* frame_counter_combo = nullptr;
    RekkaUI::ToggleSwitch* low_latency_switch = nullptr;
    QLabel* low_latency_warning = nullptr;
    QComboBox* frame_pacing_combo = nullptr;
    QComboBox* vsync_combo = nullptr;
    RekkaUI::ToggleSwitch* multicore_switch = nullptr;
    QComboBox* speed_limit_combo = nullptr;

    QWidget* frame_gen_mode_row = nullptr;
    QWidget* frame_gen_mode_divider = nullptr;
    QWidget* target_fps_row = nullptr;
    QWidget* target_fps_divider = nullptr;

    std::vector<QWidget*> perf_headers;
    std::vector<QWidget*> perf_rows;
    std::vector<QWidget*> perf_dividers;
    std::vector<QString> perf_row_titles;
    std::vector<QString> perf_row_descs;

    std::unique_ptr<ConfigurationShared::Builder> builder;

    ConfigureGraphics* graphics_tab = nullptr;
    ConfigureAudio* audio_tab = nullptr;
    ConfigureInput* input_tab = nullptr;
    QTabWidget* console_tabs = nullptr;
    ConfigureSystem* system_tab = nullptr;
    ConfigureCpu* cpu_tab = nullptr;
    ConfigureProfileManager* profile_tab = nullptr;
    ConfigureApplets* applets_tab = nullptr;
    ConfigureFilesystem* filesystem_tab = nullptr;
    QTabWidget* rekka_app_tabs = nullptr;
    ConfigureGeneral* general_tab = nullptr;
    ConfigureUi* ui_tab = nullptr;
    ConfigureHotkeys* hotkeys_tab = nullptr;
    QTabWidget* game_fixes_tabs = nullptr;
    ConfigureGraphicsAdvanced* graphics_advanced_tab = nullptr;
    ConfigureGraphicsExtensions* graphics_extensions_tab = nullptr;
    QTabWidget* developer_tabs = nullptr;
    ConfigureDebugTab* debug_tab_tab = nullptr;
    ConfigureNetwork* network_tab = nullptr;
    ConfigureWeb* web_tab = nullptr;

    bool legacy_built[10] = {};
    std::string previous_theme;
};
} // namespace RekkaUI
