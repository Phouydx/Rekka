// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>
#include <QPoint>
#include <QPointer>
#include <QString>
#include <QWidget>

#include "common/common_types.h"
#include "rekka/game/game_list.h"
#include "rekka/shell/rekka_widgets.h"
#include "qt_common/util/vk.h"

class QEvent;
class QFrame;
class QLabel;
class QLayout;
class QLineEdit;
class QStackedWidget;
class QVBoxLayout;

class HotkeyRegistry;

namespace Core {
class System;
}

namespace InputCommon {
class InputSubsystem;
}

namespace RekkaUI {

class SettingsView;

class FlowBackground;

class RekkaShell : public QWidget {
    Q_OBJECT

public:
    explicit RekkaShell(Core::System& system, HotkeyRegistry& registry,
                        InputCommon::InputSubsystem* input_subsystem,
                        std::vector<VkDeviceInfo::Record>& vk_device_records,
                        QWidget* parent = nullptr);
    ~RekkaShell() override;

    void AttachLibraryWidget(QWidget* game_list_widget);
    void DetachLibraryWidget(QWidget* game_list_widget, QLayout* target_layout);
    void SetLibraryEmpty(bool empty);

    void UpdateSelectedGame(const GameList::SelectedGameInfo& info, bool is_last_played = true);
    void UpdateStatusData(const HeroStatusData& status);
    void SetViewModeGrid(bool grid);

    void ShowLibraryPage();
    void ShowSettingsPage(int category_index = -1);
    bool IsOnSettingsPage() const;
    void RefreshSettings();
    void SetModsMuted(bool muted, const QString& tooltip = {});
    void SetCheatsMuted(bool muted, const QString& tooltip = {});

    /// Holds the moving background still, so a running game gets all of the computer.
    void SetBackgroundPaused(bool paused);

    void ClearSearch();
    void FocusSearch();

    QPoint MoreButtonPopupPos() const;
    const GameList::SelectedGameInfo& CurrentHeroGame() const;

signals:
    void PlayGameRequested(const QString& full_path, u64 program_id);
    void ModsRequested(u64 program_id, const QString& full_path);
    void GameSettingsRequested(u64 program_id, const QString& full_path);
    void CheatsRequested();
    void EffectsRequested();
    void OnlineRequested();
    void MoreMenuRequested(const QPoint& global_pos);
    void SearchTextChanged(const QString& text);
    void ViewModeChanged(bool grid_mode);
    void AddDirectoryRequested();
    void StatusItemClicked(RekkaUI::HeroStatusItem item);
    void SettingsApplied();
    void ThemeChanged();
    void ExternalContentDirsChanged();
    void LanguageChanged(const QString& locale);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    static constexpr int kLibraryPageIndex = 0;
    static constexpr int kSettingsPageIndex = 1;
    static constexpr int kLibraryHostIndex = 0;
    static constexpr int kEmptyLibraryIndex = 1;

    void BuildNavRail();
    void BuildLibraryPage();
    void BuildSettingsPage(Core::System& system, HotkeyRegistry& registry,
                           InputCommon::InputSubsystem* input_subsystem,
                           std::vector<VkDeviceInfo::Record>& vk_device_records);
    void ApplyShellStyle();
    void UpdateNavActiveState(bool on_settings);
    void RetranslateUI();
    QString FormatMetaLine(const GameList::SelectedGameInfo& info) const;

    FlowBackground* flow = nullptr;
    QFrame* nav_rail = nullptr;
    QLabel* logo_label = nullptr;
    NavRailButton* nav_library = nullptr;
    NavRailButton* nav_mods = nullptr;
    NavRailButton* nav_cheats = nullptr;
    NavRailButton* nav_effects = nullptr;
    NavRailButton* nav_online = nullptr;
    NavRailButton* nav_settings = nullptr;
    NavRailButton* nav_more = nullptr;

    QStackedWidget* content_stack = nullptr;

    QWidget* library_page = nullptr;
    HeroBanner* hero_banner = nullptr;
    QWidget* library_bar = nullptr;
    QLabel* library_title = nullptr;
    QLineEdit* search_input = nullptr;
    SegmentedControl* view_mode_segmented = nullptr;

    QWidget* library_body_wrapper = nullptr;
    QStackedWidget* library_body_stack = nullptr;
    QWidget* library_host = nullptr;
    QVBoxLayout* library_host_layout = nullptr;
    EmptyLibraryWidget* empty_library_widget = nullptr;
    QPointer<QWidget> attached_library_widget;

    SettingsView* settings_view = nullptr;

    GameList::SelectedGameInfo current_game{};
    bool current_is_last_played = true;
    QString mods_muted_tooltip;
    QString cheats_muted_tooltip;
};

} // namespace RekkaUI
