// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <QDialog>
#include <QTimer>

#include "common/common_types.h"
#include "video_core/effects/effect_library.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QSpinBox;
class QStackedWidget;
class QTreeWidget;
class QTreeWidgetItem;
class QVBoxLayout;
class QWidget;

namespace RekkaUI {
class ToggleSwitch;
}

/// Switches post-processing effects and live Frame Generation on/off and tunes them while a game
/// runs.
class ShaderMenu final : public QDialog {
    Q_OBJECT

public:
    explicit ShaderMenu(QWidget* parent);
    ~ShaderMenu() override;

    void SyncFrameGenControls();

signals:
    void FrameGenerationChanged();

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    using Compiled = std::shared_ptr<const VideoCore::Effects::CompiledEffect>;

    QWidget* BuildSidebar();
    QWidget* BuildFrameGenPage();
    QWidget* BuildShadersPage();
    void SelectSuitePage(int page_index);
    void RefreshFrameGenVisibility();

    void Tick();
    void StartScan(bool force);
    void FinishScan();
    void ReloadPreset();
    void FillList();
    void FilterList();
    void ShowTimings();
    void ShowSettings();
    void AddUniformRow(QVBoxLayout* layout, const std::string& file,
                       const VideoCore::Effects::fx::uniform& uniform);
    void AddDefinitionRows(QVBoxLayout* layout, const Compiled& effect);

    /// Applies a change to the preset, unless a game start replaced the preset in the meantime.
    void Edit(const std::function<void(VideoCore::Effects::Preset&)>& change);
    void StoreTechniques();
    void QueueSave();
    std::vector<double> CurrentValue(const std::string& file,
                                     const VideoCore::Effects::fx::uniform& uniform) const;

    VideoCore::Effects::EffectLibrary& library;

    // Sidebar navigation
    QLineEdit* search = nullptr;
    QPushButton* nav_framegen = nullptr;
    QPushButton* nav_shaders = nullptr;
    QTreeWidget* list = nullptr;
    QLabel* total = nullptr;

    // Content stack (0 = Frame Generation, 1 = Shaders & Presets, 2 = Selected Effect)
    QStackedWidget* content_stack = nullptr;

    // Frame Generation live controls
    RekkaUI::ToggleSwitch* fg_enabled = nullptr;
    QComboBox* fg_mode = nullptr;
    QWidget* fg_mode_row = nullptr;
    QSpinBox* fg_target_fps = nullptr;
    QComboBox* fg_counter = nullptr;
    QWidget* fg_target_row = nullptr;
    RekkaUI::ToggleSwitch* fg_low_latency = nullptr;
    QLabel* fg_latency_note = nullptr;

    // Shaders & Presets controls
    RekkaUI::ToggleSwitch* enabled = nullptr;
    RekkaUI::ToggleSwitch* keep_hud = nullptr;
    QComboBox* scope = nullptr;
    QScrollArea* settings = nullptr;
    QPlainTextEdit* messages = nullptr;
    QLabel* renderer_note = nullptr;

    QTimer tick_timer;
    QTimer save_timer;
    std::future<std::map<std::string, Compiled>> scan;
    std::map<std::string, Compiled> effects;
    std::string scan_messages;
    bool scan_again{};
    bool filling{};
    bool syncing_fg{};
    int active_page = 0;
    u64 seen_revision{};
    u32 ticks{};
};
