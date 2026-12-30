// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "rekka/shell/flow_background.h"
#include "rekka/shell/rekka_shell.h"

#include <QAbstractButton>
#include <QColor>
#include <QComboBox>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPalette>
#include <QPixmap>
#include <QPushButton>
#include <QSizePolicy>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStringList>
#include <QTabWidget>
#include <QVBoxLayout>

#include "rekka/shell/rekka_settings_view.h"

namespace RekkaUI {

RekkaShell::RekkaShell(Core::System& system, HotkeyRegistry& registry,
                       InputCommon::InputSubsystem* input_subsystem,
                       std::vector<VkDeviceInfo::Record>& vk_device_records, QWidget* parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("RekkaShell"));
    setAttribute(Qt::WA_StyledBackground, true);

    auto* root_layout = new QHBoxLayout(this);
    root_layout->setContentsMargins(0, 0, 0, 0);
    root_layout->setSpacing(0);

    BuildNavRail();
    root_layout->addWidget(nav_rail, 0);

    content_stack = new QStackedWidget(this);
    content_stack->setObjectName(QStringLiteral("RekkaContentStack"));
    content_stack->setFrameShape(QFrame::NoFrame);
    content_stack->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    BuildLibraryPage();
    BuildSettingsPage(system, registry, input_subsystem, vk_device_records);

    root_layout->addWidget(content_stack, 1);

    ApplyShellStyle();

    const QColor page(0x1c, 0x1f, 0x24);
    flow = new FlowBackground(this);
    hero_banner->SetFlow(flow, library_bar);
    flow->Attach(nav_rail, {.base = QColor(0x11, 0x13, 0x16), .strength = 0.45});
    flow->Attach(library_bar, {.base = page,
                               .strength = 0.7,
                               .fade = FlowBackground::Fade::Bottom,
                               .corner = library_bar});
    flow->Attach(empty_library_widget, {.base = page, .strength = 0.8});
    settings_view->SetFlow(flow);
    connect(settings_view, &SettingsView::SettingsApplied, flow, &FlowBackground::Refresh);

    content_stack->setCurrentIndex(kLibraryPageIndex);
    UpdateNavActiveState(false);
    UpdateSelectedGame(GameList::SelectedGameInfo{}, true);
}

RekkaShell::~RekkaShell() = default;

void RekkaShell::SetBackgroundPaused(bool paused) {
    flow->SetPaused(paused);
}

void RekkaShell::BuildNavRail() {
    nav_rail = new QFrame(this);
    nav_rail->setObjectName(QStringLiteral("RekkaNavRail"));
    nav_rail->setFrameShape(QFrame::NoFrame);
    nav_rail->setFixedWidth(76);
    nav_rail->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);

    auto* nav_layout = new QVBoxLayout(nav_rail);
    nav_layout->setContentsMargins(8, 12, 8, 12);
    nav_layout->setSpacing(6);

    logo_label = new QLabel(nav_rail);
    logo_label->setObjectName(QStringLiteral("RekkaNavLogo"));
    logo_label->setPixmap(QIcon(QStringLiteral(":/img/rekka.ico")).pixmap(40, 40));
    logo_label->setAlignment(Qt::AlignCenter);
    logo_label->setFixedSize(40, 40);
    logo_label->setCursor(Qt::PointingHandCursor);
    logo_label->setToolTip(tr("Rekka"));
    logo_label->installEventFilter(this);
    nav_layout->addWidget(logo_label, 0, Qt::AlignHCenter);
    nav_layout->addSpacing(4);

    nav_library = new NavRailButton(NavIcon::Library, tr("Library"), nav_rail);
    nav_library->setCheckable(true);
    nav_library->setChecked(true);
    nav_library->setToolTip(tr("Game Library"));
    nav_layout->addWidget(nav_library, 0, Qt::AlignHCenter);

    nav_effects = new NavRailButton(NavIcon::Effects, tr("Graphics"), nav_rail);
    nav_effects->setCheckable(false);
    nav_effects->setToolTip(tr("Graphics Suite (Ctrl+G)"));
    nav_layout->addWidget(nav_effects, 0, Qt::AlignHCenter);

    nav_online = new NavRailButton(NavIcon::Online, tr("Online"), nav_rail);
    nav_online->setCheckable(false);
    nav_online->setToolTip(tr("Online & Multiplayer"));
    nav_layout->addWidget(nav_online, 0, Qt::AlignHCenter);

    nav_layout->addStretch(1);

    nav_settings = new NavRailButton(NavIcon::Settings, tr("Settings"), nav_rail);
    nav_settings->setCheckable(true);
    nav_settings->setChecked(false);
    nav_settings->setToolTip(tr("Settings"));
    nav_layout->addWidget(nav_settings, 0, Qt::AlignHCenter);

    nav_mods = new NavRailButton(NavIcon::Mods, tr("Mods"), nav_rail);
    nav_mods->setCheckable(false);
    nav_mods->setToolTip(tr("Manage Mods"));
    nav_layout->addWidget(nav_mods, 0, Qt::AlignHCenter);

    nav_cheats = new NavRailButton(NavIcon::Cheats, tr("Cheats"), nav_rail);
    nav_cheats->setCheckable(false);
    nav_cheats->setToolTip(tr("Cheats"));
    nav_layout->addWidget(nav_cheats, 0, Qt::AlignHCenter);

    nav_more = new NavRailButton(NavIcon::More, tr("More"), nav_rail);
    nav_more->setCheckable(false);
    nav_more->setToolTip(tr("More Actions"));
    nav_layout->addWidget(nav_more, 0, Qt::AlignHCenter);

    connect(nav_library, &QAbstractButton::clicked, this, [this] { ShowLibraryPage(); });
    connect(nav_mods, &QAbstractButton::clicked, this, [this] {
        emit ModsRequested(current_game.valid ? current_game.program_id : 0,
                           current_game.valid ? current_game.full_path : QString{});
    });
    connect(nav_cheats, &QAbstractButton::clicked, this, &RekkaShell::CheatsRequested);
    connect(nav_effects, &QAbstractButton::clicked, this, &RekkaShell::EffectsRequested);
    connect(nav_online, &QAbstractButton::clicked, this, &RekkaShell::OnlineRequested);
    connect(nav_settings, &QAbstractButton::clicked, this, [this] {
        if (IsOnSettingsPage()) {
            UpdateNavActiveState(true);
            return;
        }
        ShowSettingsPage();
    });
    connect(nav_more, &QAbstractButton::clicked, this,
            [this] { emit MoreMenuRequested(MoreButtonPopupPos()); });
}

void RekkaShell::BuildLibraryPage() {
    library_page = new QWidget(content_stack);
    library_page->setObjectName(QStringLiteral("RekkaLibraryPage"));
    library_page->setAttribute(Qt::WA_StyledBackground, true);

    auto* library_layout = new QVBoxLayout(library_page);
    library_layout->setContentsMargins(0, 0, 0, 0);
    library_layout->setSpacing(0);

    hero_banner = new HeroBanner(library_page);
    if (hero_banner->minimumHeight() == 0 && hero_banner->maximumHeight() >= QWIDGETSIZE_MAX) {
        hero_banner->setFixedHeight(248);
    }
    library_layout->addWidget(hero_banner, 0);

    connect(hero_banner, &HeroBanner::PlayClicked, this, [this] {
        if (current_game.valid && !current_game.full_path.isEmpty()) {
            emit PlayGameRequested(current_game.full_path, current_game.program_id);
        }
    });
    connect(hero_banner, &HeroBanner::ModsClicked, this, [this] {
        if (current_game.valid) {
            emit ModsRequested(current_game.program_id, current_game.full_path);
        }
    });
    connect(hero_banner, &HeroBanner::GameSettingsClicked, this, [this] {
        if (current_game.valid) {
            emit GameSettingsRequested(current_game.program_id, current_game.full_path);
        }
    });
    connect(hero_banner, &HeroBanner::StatusItemClicked, this, &RekkaShell::StatusItemClicked);

    library_bar = new QWidget(library_page);
    library_bar->setObjectName(QStringLiteral("RekkaLibraryBar"));
    library_bar->setAttribute(Qt::WA_StyledBackground, true);

    auto* bar_layout = new QHBoxLayout(library_bar);
    bar_layout->setContentsMargins(36, 20, 36, 12);
    bar_layout->setSpacing(12);

    library_title = new QLabel(tr("Library"), library_bar);
    library_title->setObjectName(QStringLiteral("RekkaLibraryTitle"));
    bar_layout->addWidget(library_title, 0, Qt::AlignVCenter);

    bar_layout->addStretch(1);

    search_input = new QLineEdit(library_bar);
    search_input->setObjectName(QStringLiteral("RekkaSearchInput"));
    search_input->setPlaceholderText(tr("Search your games"));
    search_input->setFixedSize(280, 34);
    search_input->setClearButtonEnabled(true);
    search_input->installEventFilter(this);
    {
        QPalette search_palette = search_input->palette();
        search_palette.setColor(QPalette::PlaceholderText, QColor(0x72, 0x79, 0x86));
        search_input->setPalette(search_palette);
    }
    bar_layout->addWidget(search_input, 0, Qt::AlignVCenter);

    view_mode_segmented = new SegmentedControl(QStringList{tr("Covers"), tr("List")}, library_bar);
    view_mode_segmented->setCurrentIndex(0, false);
    bar_layout->addWidget(view_mode_segmented, 0, Qt::AlignVCenter);

    library_layout->addWidget(library_bar, 0);

    connect(search_input, &QLineEdit::textChanged, this, &RekkaShell::SearchTextChanged);
    connect(view_mode_segmented, &SegmentedControl::currentIndexChanged, this,
            [this](int index) { emit ViewModeChanged(index == 0); });

    library_body_wrapper = new QWidget(library_page);
    library_body_wrapper->setObjectName(QStringLiteral("RekkaLibraryBody"));
    library_body_wrapper->setAttribute(Qt::WA_StyledBackground, true);

    auto* body_layout = new QVBoxLayout(library_body_wrapper);
    body_layout->setContentsMargins(28, 0, 28, 16);
    body_layout->setSpacing(0);

    library_body_stack = new QStackedWidget(library_body_wrapper);
    library_body_stack->setObjectName(QStringLiteral("RekkaLibraryBodyStack"));
    library_body_stack->setFrameShape(QFrame::NoFrame);

    library_host = new QWidget(library_body_stack);
    library_host->setObjectName(QStringLiteral("RekkaLibraryHost"));
    library_host->setAttribute(Qt::WA_StyledBackground, true);
    library_host_layout = new QVBoxLayout(library_host);
    library_host_layout->setContentsMargins(0, 0, 0, 0);
    library_host_layout->setSpacing(0);
    library_body_stack->addWidget(library_host);

    empty_library_widget = new EmptyLibraryWidget(library_body_stack);
    library_body_stack->addWidget(empty_library_widget);

    connect(empty_library_widget, &EmptyLibraryWidget::AddDirectoryClicked, this,
            &RekkaShell::AddDirectoryRequested);

    library_body_stack->setCurrentIndex(kLibraryHostIndex);
    body_layout->addWidget(library_body_stack, 1);

    library_layout->addWidget(library_body_wrapper, 1);

    content_stack->addWidget(library_page);
}

void RekkaShell::BuildSettingsPage(Core::System& system, HotkeyRegistry& registry,
                                   InputCommon::InputSubsystem* input_subsystem,
                                   std::vector<VkDeviceInfo::Record>& vk_device_records) {
    settings_view =
        new SettingsView(system, registry, input_subsystem, vk_device_records, content_stack);
    content_stack->addWidget(settings_view);

    connect(settings_view, &SettingsView::SettingsApplied, this, &RekkaShell::SettingsApplied);
    connect(settings_view, &SettingsView::ThemeChanged, this, &RekkaShell::ThemeChanged);
    connect(settings_view, &SettingsView::ExternalContentDirsChanged, this,
            &RekkaShell::ExternalContentDirsChanged);
    connect(settings_view, &SettingsView::LanguageChanged, this, &RekkaShell::LanguageChanged);
}

void RekkaShell::ApplyShellStyle() {
    setStyleSheet(QStringLiteral(
        "QWidget#RekkaShell {"
        "    background-color: #1c1f24;"
        "}"
        "QFrame#RekkaNavRail {"
        "    background-color: #111316;"
        "    border: none;"
        "    border-radius: 0px;"
        "    border-right: 1px solid #1e2127;"
        "}"
        "QLabel#RekkaNavLogo {"
        "    background: transparent;"
        "    border: none;"
        "}"
        "QStackedWidget#RekkaContentStack,"
        "QStackedWidget#RekkaLibraryBodyStack {"
        "    background-color: #1c1f24;"
        "    border: none;"
        "    border-radius: 0px;"
        "}"
        "QWidget#RekkaLibraryPage,"
        "QWidget#RekkaLibraryBar,"
        "QWidget#RekkaLibraryBody,"
        "QWidget#RekkaLibraryHost {"
        "    background-color: #1c1f24;"
        "    border: none;"
        "}"
        "QLabel#RekkaLibraryTitle {"
        "    color: #ffffff;"
        "    font-size: 20px;"
        "    font-weight: 700;"
        "    background: transparent;"
        "    border: none;"
        "}"
        "QLineEdit#RekkaSearchInput {"
        "    background-color: #131519;"
        "    border: 1px solid #292d36;"
        "    border-radius: 8px;"
        "    padding: 4px 12px;"
        "    color: #f0f2f5;"
        "    font-size: 13px;"
        "}"
        "QLineEdit#RekkaSearchInput:hover {"
        "    border: 1px solid #383e4a;"
        "}"
        "QLineEdit#RekkaSearchInput:focus {"
        "    border: 1px solid #c81515;"
        "}"));
}

void RekkaShell::AttachLibraryWidget(QWidget* game_list_widget) {
    if (game_list_widget == nullptr || library_host == nullptr || library_host_layout == nullptr) {
        return;
    }

    if (attached_library_widget == game_list_widget &&
        library_host_layout->indexOf(game_list_widget) >= 0) {
        game_list_widget->show();
        return;
    }

    if (attached_library_widget != nullptr && attached_library_widget != game_list_widget) {
        library_host_layout->removeWidget(attached_library_widget);
    }

    if (QWidget* prev_parent = game_list_widget->parentWidget();
        prev_parent != nullptr && prev_parent != library_host) {
        if (QLayout* prev_layout = prev_parent->layout(); prev_layout != nullptr) {
            prev_layout->removeWidget(game_list_widget);
        }
    }

    game_list_widget->setParent(library_host);
    library_host_layout->addWidget(game_list_widget);
    game_list_widget->show();
    attached_library_widget = game_list_widget;
}

void RekkaShell::DetachLibraryWidget(QWidget* game_list_widget, QLayout* target_layout) {
    if (game_list_widget == nullptr) {
        return;
    }

    const bool was_not_hidden = !game_list_widget->isHidden();

    if (library_host_layout != nullptr) {
        library_host_layout->removeWidget(game_list_widget);
    }
    if (attached_library_widget == game_list_widget) {
        attached_library_widget.clear();
    }

    if (target_layout != nullptr) {
        if (QWidget* target_parent = target_layout->parentWidget(); target_parent != nullptr) {
            game_list_widget->setParent(target_parent);
        }
        target_layout->addWidget(game_list_widget);
        if (was_not_hidden) {
            game_list_widget->show();
        }
    } else if (QWidget* shell_parent = parentWidget(); shell_parent != nullptr) {
        game_list_widget->setParent(shell_parent);
    } else {
        game_list_widget->setParent(nullptr);
    }
}

void RekkaShell::SetLibraryEmpty(bool empty) {
    if (library_body_stack != nullptr) {
        library_body_stack->setCurrentIndex(empty ? kEmptyLibraryIndex : kLibraryHostIndex);
    }
}

void RekkaShell::UpdateSelectedGame(const GameList::SelectedGameInfo& info, bool is_last_played) {
    current_game = info;
    current_is_last_played = is_last_played;

    if (hero_banner == nullptr) {
        return;
    }

    if (!info.valid) {
        hero_banner->SetGame(tr("Library"), tr("No game selected"),
                             tr("Add a game folder to start playing."), QPixmap{}, false);
        return;
    }

    const QString eyebrow = is_last_played ? tr("Last played") : tr("Selected game");
    const QString title =
        info.title.trimmed().isEmpty() ? tr("Unknown Title") : info.title.trimmed();
    const QString meta_line = FormatMetaLine(info);

    hero_banner->SetGame(eyebrow, title, meta_line, info.cover, true);
}

void RekkaShell::UpdateStatusData(const HeroStatusData& status) {
    if (hero_banner != nullptr) {
        hero_banner->SetStatusData(status);
    }
}

void RekkaShell::SetViewModeGrid(bool grid) {
    if (view_mode_segmented != nullptr) {
        view_mode_segmented->setCurrentIndex(grid ? 0 : 1, false);
    }
}

void RekkaShell::ShowLibraryPage() {
    const bool leaving_settings = IsOnSettingsPage();

    if (content_stack != nullptr) {
        content_stack->setCurrentIndex(kLibraryPageIndex);
    }
    UpdateNavActiveState(false);

    if (leaving_settings && settings_view != nullptr) {
        settings_view->ApplyAllChanges();
    }
}

void RekkaShell::ShowSettingsPage(int category_index) {
    if (settings_view != nullptr) {
        settings_view->SyncFromSettings();
        settings_view->SetCategoryIndex(category_index >= 0 ? category_index
                                                            : settings_view->CurrentCategory());
    }

    if (content_stack != nullptr) {
        content_stack->setCurrentIndex(kSettingsPageIndex);
    }
    UpdateNavActiveState(true);
}

bool RekkaShell::IsOnSettingsPage() const {
    return content_stack != nullptr && content_stack->currentIndex() == kSettingsPageIndex;
}

void RekkaShell::RefreshSettings() {
    if (settings_view != nullptr) {
        settings_view->SyncFromSettings();
    }
}

void RekkaShell::SetModsMuted(bool muted, const QString& tooltip) {
    mods_muted_tooltip = muted ? tooltip : QString{};
    if (nav_mods != nullptr) {
        nav_mods->SetMuted(muted);
        if (!tooltip.isEmpty()) {
            nav_mods->setToolTip(tooltip);
        } else if (!muted) {
            nav_mods->setToolTip(tr("Manage Mods"));
        }
    }
    if (hero_banner != nullptr) {
        hero_banner->SetModsMuted(muted, tooltip);
    }
}

void RekkaShell::SetCheatsMuted(bool muted, const QString& tooltip) {
    cheats_muted_tooltip = muted ? tooltip : QString{};
    if (nav_cheats != nullptr) {
        nav_cheats->SetMuted(muted);
        if (!tooltip.isEmpty()) {
            nav_cheats->setToolTip(tooltip);
        } else if (!muted) {
            nav_cheats->setToolTip(tr("Cheats"));
        }
    }
}

void RekkaShell::ClearSearch() {
    if (search_input != nullptr) {
        search_input->clear();
    }
}

void RekkaShell::FocusSearch() {
    if (IsOnSettingsPage()) {
        ShowLibraryPage();
    }
    if (search_input != nullptr) {
        search_input->setFocus(Qt::ShortcutFocusReason);
        search_input->selectAll();
    }
}

QPoint RekkaShell::MoreButtonPopupPos() const {
    if (nav_more != nullptr) {
        return nav_more->mapToGlobal(QPoint(nav_more->width() + 10, 0));
    }
    if (nav_rail != nullptr) {
        return nav_rail->mapToGlobal(QPoint(nav_rail->width() + 4, nav_rail->height() - 48));
    }
    return mapToGlobal(QPoint(80, height() - 48));
}

const GameList::SelectedGameInfo& RekkaShell::CurrentHeroGame() const {
    return current_game;
}

bool RekkaShell::eventFilter(QObject* watched, QEvent* event) {
    if (event == nullptr) {
        return QWidget::eventFilter(watched, event);
    }

    if (logo_label != nullptr && watched == logo_label && event->type() == QEvent::MouseButtonRelease) {
        const auto* mouse_event = static_cast<QMouseEvent*>(event);
        if (mouse_event->button() == Qt::LeftButton &&
            logo_label->rect().contains(mouse_event->position().toPoint())) {
            ShowLibraryPage();
            return true;
        }
    } else if (search_input != nullptr && watched == search_input && event->type() == QEvent::KeyPress) {
        const auto* key_event = static_cast<QKeyEvent*>(event);
        if (key_event->key() == Qt::Key_Escape && !search_input->text().isEmpty()) {
            search_input->clear();
            return true;
        }
    }

    return QWidget::eventFilter(watched, event);
}

void RekkaShell::changeEvent(QEvent* event) {
    if (event != nullptr && event->type() == QEvent::LanguageChange) {
        RetranslateUI();
    }
    QWidget::changeEvent(event);
}

void RekkaShell::UpdateNavActiveState(bool on_settings) {
    if (nav_library != nullptr) {
        nav_library->setChecked(!on_settings);
    }
    if (nav_settings != nullptr) {
        nav_settings->setChecked(on_settings);
    }
}

void RekkaShell::RetranslateUI() {
    if (logo_label != nullptr) {
        logo_label->setToolTip(tr("Rekka"));
    }
    if (nav_library != nullptr) {
        nav_library->setText(tr("Library"));
        nav_library->setToolTip(tr("Game Library"));
    }
    if (nav_mods != nullptr) {
        nav_mods->setText(tr("Mods"));
        nav_mods->setToolTip(nav_mods->IsMuted() && !mods_muted_tooltip.isEmpty()
                                 ? mods_muted_tooltip
                                 : tr("Manage Mods"));
    }
    if (nav_cheats != nullptr) {
        nav_cheats->setText(tr("Cheats"));
        nav_cheats->setToolTip(nav_cheats->IsMuted() && !cheats_muted_tooltip.isEmpty()
                                   ? cheats_muted_tooltip
                                   : tr("Cheats"));
    }
    if (nav_effects != nullptr) {
        nav_effects->setText(tr("Graphics"));
        nav_effects->setToolTip(tr("Graphics Suite (Ctrl+G)"));
    }
    if (nav_online != nullptr) {
        nav_online->setText(tr("Online"));
        nav_online->setToolTip(tr("Online & Multiplayer"));
    }
    if (nav_settings != nullptr) {
        nav_settings->setText(tr("Settings"));
        nav_settings->setToolTip(tr("Settings"));
    }
    if (nav_more != nullptr) {
        nav_more->setText(tr("More"));
        nav_more->setToolTip(tr("More Actions"));
    }
    if (library_title != nullptr) {
        library_title->setText(tr("Library"));
    }
    if (search_input != nullptr) {
        search_input->setPlaceholderText(tr("Search your games"));
    }
    UpdateSelectedGame(current_game, current_is_last_played);
}

QString RekkaShell::FormatMetaLine(const GameList::SelectedGameInfo& info) const {
    QStringList parts;

    const QString version = info.version.trimmed();
    if (!version.isEmpty()) {
        parts.append(version);
    }

    if (info.play_time_seconds == 0) {
        parts.append(tr("Not played yet"));
    } else if (info.play_time_seconds < 60) {
        parts.append(tr("< 1 min played"));
    } else if (info.play_time_seconds < 3600) {
        const u64 minutes = info.play_time_seconds / 60;
        parts.append(tr("%1 min played").arg(minutes));
    } else {
        const u64 hours = info.play_time_seconds / 3600;
        parts.append(tr("%1 h played").arg(hours));
    }

    if (info.mod_count == 1) {
        parts.append(tr("1 mod on"));
    } else if (info.mod_count > 1) {
        parts.append(tr("%1 mods on").arg(info.mod_count));
    }

    return parts.join(QStringLiteral(" \u00B7 "));
}

} // namespace RekkaUI
