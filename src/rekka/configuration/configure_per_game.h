// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <string>
#include <vector>

#include <QDialog>
#include <QList>

#include "configuration/shared_widget.h"
#include "core/file_sys/vfs/vfs_types.h"
#include "frontend_common/config.h"
#include "qt_common/config/qt_config.h"
#include "qt_common/config/shared_translation.h"
#include "qt_common/util/vk.h"
#include "rekka/configuration/configuration_shared.h"

namespace Core {
class System;
}

namespace InputCommon {
class InputSubsystem;
}

class ConfigurePerGameAddons;
class ConfigureAudio;
class ConfigureCpu;
class ConfigureGraphics;
class ConfigureGraphicsAdvanced;
class ConfigureGraphicsExtensions;
class ConfigureInputPerGame;
class ConfigureSystem;
class ConfigureNetwork;
class ConfigureApplets;

class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QTabWidget;
class QWidget;

class ConfigurePerGame : public QDialog {
    Q_OBJECT

public:
    // Cannot use std::filesystem::path due to https://bugreports.qt.io/browse/QTBUG-73263
    explicit ConfigurePerGame(QWidget* parent, u64 title_id_, const std::string& file_name,
                              std::vector<VkDeviceInfo::Record>& vk_device_records,
                              Core::System& system_);
    ~ConfigurePerGame() override;

    /// Save all button configurations to settings file
    void ApplyConfiguration();

    void LoadFromFile(FileSys::VirtualFile file_);

private:
    void changeEvent(QEvent* event) override;
    void RetranslateUI();

    void BuildLayout();
    QWidget* BuildOverviewPage();
    QWidget* WrapCategoryPage(const QString& title, const QString& subtitle, QWidget* content,
                              bool use_scroll = false);
    void SelectCategory(int index);
    void FilterCategories(const QString& query);
    void HandleApplyButtonClicked();
    void LoadConfiguration();

    FileSys::VirtualFile file;
    u64 title_id;

    std::unique_ptr<QtConfig> game_config;

    Core::System& system;
    std::unique_ptr<ConfigurationShared::Builder> builder;
    std::shared_ptr<std::vector<ConfigurationShared::Tab*>> tab_group;

    // Sidebar & layout widgets (parent-owned by QDialog)
    QFrame* nav_column = nullptr;
    QLabel* sidebar_icon = nullptr;
    QLabel* sidebar_title = nullptr;
    QLabel* sidebar_subtitle = nullptr;
    QLineEdit* search_input = nullptr;
    std::vector<QPushButton*> category_buttons;
    QStackedWidget* content_stack = nullptr;
    QLabel* runtime_note = nullptr;
    QPushButton* apply_button = nullptr;
    QPushButton* cancel_button = nullptr;
    QPushButton* ok_button = nullptr;

    // Overview metadata displays (parent-owned)
    QLabel* overview_icon = nullptr;
    QLabel* display_name = nullptr;
    QLabel* display_developer = nullptr;
    QLabel* display_version = nullptr;
    QLabel* display_build_id = nullptr;
    QLabel* display_title_id = nullptr;
    QLabel* display_format = nullptr;
    QLabel* display_size = nullptr;
    QLabel* display_filename = nullptr;

    QTabWidget* adv_graphics_tabs = nullptr;
    QTabWidget* system_tabs = nullptr;

    // Configuration tabs (destroyed before QDialog children)
    std::unique_ptr<ConfigurePerGameAddons> addons_tab;
    std::unique_ptr<ConfigureAudio> audio_tab;
    std::unique_ptr<ConfigureCpu> cpu_tab;
    std::unique_ptr<ConfigureGraphicsAdvanced> graphics_advanced_tab;
    std::unique_ptr<ConfigureGraphicsExtensions> graphics_extensions_tab;
    std::unique_ptr<ConfigureGraphics> graphics_tab;
    std::unique_ptr<ConfigureInputPerGame> input_tab;
    std::unique_ptr<ConfigureSystem> system_tab;
    std::unique_ptr<ConfigureNetwork> network_tab;
    std::unique_ptr<ConfigureApplets> applets_tab;
};
