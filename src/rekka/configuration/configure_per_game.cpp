// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <fmt/ranges.h>

#include <QAbstractButton>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QString>
#include <QTabWidget>
#include <QVBoxLayout>

#include "common/fs/fs_util.h"
#include "common/hex_util.h"
#include "common/settings_enums.h"
#include "common/settings_input.h"
#include "configuration/shared_widget.h"
#include "core/core.h"
#include "core/file_sys/content_archive.h"
#include "core/file_sys/control_metadata.h"
#include "core/file_sys/patch_manager.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/xts_archive.h"
#include "core/loader/loader.h"
#include "core/loader/nso.h"
#include "frontend_common/config.h"
#include "qt_common/config/uisettings.h"
#include "qt_common/qt_common.h"
#include "qt_common/util/vk.h"
#include "rekka/configuration/configuration_shared.h"
#include "rekka/configuration/configure_applets.h"
#include "rekka/configuration/configure_audio.h"
#include "rekka/configuration/configure_cpu.h"
#include "rekka/configuration/configure_graphics.h"
#include "rekka/configuration/configure_graphics_advanced.h"
#include "rekka/configuration/configure_graphics_extensions.h"
#include "rekka/configuration/configure_input_per_game.h"
#include "rekka/configuration/configure_network.h"
#include "rekka/configuration/configure_per_game.h"
#include "rekka/configuration/configure_per_game_addons.h"
#include "rekka/configuration/configure_system.h"
#include "rekka/util/util.h"

namespace {

constexpr int kSidebarWidth = 240;
constexpr int kCategoryHeight = 36;

/// The build id of the game's main module as it runs (the update applied), "" when it has
/// none (homebrew): what its cheat files are named after
QString ReadBuildId(Core::System& system, u64 title_id) {
    const auto nca =
        system.GetContentProvider().GetEntry(title_id, FileSys::ContentRecordType::Program);
    if (!nca || !nca->GetExeFS()) {
        return {};
    }
    const FileSys::PatchManager pm{title_id, system.GetFileSystemController(),
                                   system.GetContentProvider()};
    const auto exefs = pm.PatchExeFS(nca->GetExeFS());
    const auto main = exefs ? exefs->GetFile("main") : nullptr;
    std::array<u8, 0x20> build_id{};
    if (!main || main->ReadBytes(build_id.data(), build_id.size(),
                                 offsetof(Loader::NSOHeader, build_id)) != build_id.size()) {
        return {};
    }
    return QString::fromStdString(Common::HexToString(build_id, true));
}

QPixmap MakeRoundedPixmap(const QPixmap& source, int size, int radius) {
    QPixmap target(size, size);
    target.fill(Qt::transparent);
    if (source.isNull()) {
        return target;
    }
    QPainter painter(&target);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    QPainterPath path;
    path.addRoundedRect(0, 0, size, size, radius, radius);
    painter.setClipPath(path);
    const QPixmap scaled =
        source.scaled(size, size, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    const int x = (size - scaled.width()) / 2;
    const int y = (size - scaled.height()) / 2;
    painter.drawPixmap(x, y, scaled);
    return target;
}

QFrame* MakeDivider(QWidget* parent) {
    auto* line = new QFrame(parent);
    line->setFixedHeight(1);
    line->setStyleSheet(QStringLiteral("background: #262a33; border: none;"));
    return line;
}

QLabel* MakeMetaRow(QVBoxLayout* col, QWidget* parent, const QString& label_text,
                    bool add_divider) {
    auto* row = new QWidget(parent);
    row->setStyleSheet(QStringLiteral("background: transparent;"));
    auto* row_layout = new QHBoxLayout(row);
    row_layout->setContentsMargins(0, 10, 0, 10);
    row_layout->setSpacing(16);

    auto* key = new QLabel(label_text, row);
    key->setObjectName(QStringLiteral("RekkaRowTitle"));
    key->setFixedWidth(120);
    row_layout->addWidget(key, 0, Qt::AlignVCenter);

    auto* value = new QLabel(QStringLiteral("\u2014"), row);
    value->setObjectName(QStringLiteral("RekkaMetaValue"));
    value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    value->setWordWrap(true);
    row_layout->addWidget(value, 1, Qt::AlignVCenter);

    col->addWidget(row);
    if (add_divider) {
        col->addWidget(MakeDivider(parent));
    }
    return value;
}

} // Anonymous namespace

ConfigurePerGame::ConfigurePerGame(QWidget* parent, u64 title_id_, const std::string& file_name,
                                   std::vector<VkDeviceInfo::Record>& vk_device_records,
                                   Core::System& system_)
    : QDialog(parent), title_id{title_id_}, system{system_},
      builder{std::make_unique<ConfigurationShared::Builder>(this, !system_.IsPoweredOn())},
      tab_group{std::make_shared<std::vector<ConfigurationShared::Tab*>>()} {
    const auto file_path = std::filesystem::path(Common::FS::ToU8String(file_name));
    const auto config_file_name = title_id == 0 ? Common::FS::PathToUTF8String(file_path.filename())
                                                : fmt::format("{:016X}", title_id);
    game_config = std::make_unique<QtConfig>(config_file_name, Config::ConfigType::PerGameConfig);
    addons_tab = std::make_unique<ConfigurePerGameAddons>(system_, this);
    audio_tab = std::make_unique<ConfigureAudio>(system_, tab_group, *builder, this);
    cpu_tab = std::make_unique<ConfigureCpu>(system_, tab_group, *builder, this);
    graphics_advanced_tab =
        std::make_unique<ConfigureGraphicsAdvanced>(system_, tab_group, *builder, this);
    graphics_extensions_tab =
        std::make_unique<ConfigureGraphicsExtensions>(system_, tab_group, *builder, this);
    graphics_tab = std::make_unique<ConfigureGraphics>(
        system_, vk_device_records, [&]() { graphics_advanced_tab->ExposeComputeOption(); },
        [](Settings::AspectRatio, Settings::ResolutionSetup) {}, tab_group, *builder, this);
    input_tab = std::make_unique<ConfigureInputPerGame>(system_, game_config.get(), this);
    system_tab = std::make_unique<ConfigureSystem>(system_, tab_group, *builder, this);
    network_tab = std::make_unique<ConfigureNetwork>(system_, this);
    applets_tab = std::make_unique<ConfigureApplets>(system_, tab_group, *builder, this);

    setObjectName(QStringLiteral("RekkaPerGameDialog"));
    setFocusPolicy(Qt::ClickFocus);
    setWindowTitle(tr("Properties"));
    resize(1040, 690);
    setMinimumSize(880, 560);

    addons_tab->SetTitleId(title_id);

    BuildLayout();
    LoadConfiguration();
    SelectCategory(0);
}

ConfigurePerGame::~ConfigurePerGame() = default;

void ConfigurePerGame::BuildLayout() {
    auto* dialog_root = new QVBoxLayout(this);
    dialog_root->setContentsMargins(0, 0, 0, 0);
    dialog_root->setSpacing(0);

    auto* body = new QWidget(this);
    auto* body_layout = new QHBoxLayout(body);
    body_layout->setContentsMargins(0, 0, 0, 0);
    body_layout->setSpacing(0);

    // ---- Left sidebar matching Rekka General Settings ----
    nav_column = new QFrame(body);
    nav_column->setObjectName(QStringLiteral("RekkaSettingsNav"));
    nav_column->setFixedWidth(kSidebarWidth);

    auto* nav_layout = new QVBoxLayout(nav_column);
    nav_layout->setContentsMargins(14, 16, 14, 14);
    nav_layout->setSpacing(4);

    auto* game_card = new QWidget(nav_column);
    game_card->setStyleSheet(QStringLiteral("background: transparent;"));
    auto* card_layout = new QHBoxLayout(game_card);
    card_layout->setContentsMargins(2, 0, 2, 10);
    card_layout->setSpacing(10);

    sidebar_icon = new QLabel(game_card);
    sidebar_icon->setFixedSize(48, 48);
    sidebar_icon->setStyleSheet(
        QStringLiteral("background: #101215; border: 1px solid #262a33; border-radius: 8px;"));
    sidebar_icon->setAlignment(Qt::AlignCenter);
    card_layout->addWidget(sidebar_icon, 0, Qt::AlignTop);

    auto* card_text = new QVBoxLayout();
    card_text->setContentsMargins(0, 2, 0, 0);
    card_text->setSpacing(2);

    sidebar_title = new QLabel(tr("Game Properties"), game_card);
    sidebar_title->setObjectName(QStringLiteral("RekkaSidebarGameTitle"));
    sidebar_title->setWordWrap(true);
    card_text->addWidget(sidebar_title);

    sidebar_subtitle = new QLabel(QString{}, game_card);
    sidebar_subtitle->setObjectName(QStringLiteral("RekkaSidebarGameSub"));
    sidebar_subtitle->setWordWrap(true);
    card_text->addWidget(sidebar_subtitle);

    card_layout->addLayout(card_text, 1);
    nav_layout->addWidget(game_card);

    search_input = new QLineEdit(nav_column);
    search_input->setObjectName(QStringLiteral("RekkaSearchInput"));
    search_input->setPlaceholderText(tr("Search settings"));
    search_input->setClearButtonEnabled(true);
    search_input->setFixedHeight(34);
    nav_layout->addWidget(search_input);
    nav_layout->addSpacing(8);

    const std::array<QString, 9> labels = {
        tr("Overview"),   tr("Add-Ons"),  tr("Graphics"), tr("Rekka Graphics"), tr("Adv. Graphics"),
        tr("Audio"),      tr("System"),   tr("Controls"), tr("Network"),
    };

    category_buttons.reserve(labels.size());
    for (int i = 0; i < static_cast<int>(labels.size()); ++i) {
        auto* btn = new QPushButton(labels[i], nav_column);
        btn->setObjectName(QStringLiteral("RekkaCategoryButton"));
        btn->setCheckable(true);
        btn->setAutoDefault(false);
        btn->setDefault(false);
        btn->setFixedHeight(kCategoryHeight);
        btn->setCursor(Qt::PointingHandCursor);
        connect(btn, &QPushButton::clicked, this, [this, i] { SelectCategory(i); });
        nav_layout->addWidget(btn);
        category_buttons.push_back(btn);
    }

    nav_layout->addStretch(1);

    connect(search_input, &QLineEdit::textChanged, this, &ConfigurePerGame::FilterCategories);

    // ---- Right content stack matching Rekka General Settings ----
    content_stack = new QStackedWidget(body);
    content_stack->setObjectName(QStringLiteral("RekkaSettingsContent"));

    // 0: Overview
    content_stack->addWidget(BuildOverviewPage());

    // 1: Add-Ons
    content_stack->addWidget(WrapCategoryPage(
        tr("Add-Ons"), tr("Toggle updates, DLC, mods, and cheats for this title."),
        addons_tab.get()));

    // 2: Graphics
    content_stack->addWidget(WrapCategoryPage(
        tr("Graphics"), tr("Per-game renderer, resolution, scaling, and display overrides."),
        graphics_tab.get()));

    // 3: Graphics-RL
    content_stack->addWidget(WrapCategoryPage(
        tr("Rekka Graphics"),
        tr("Per-game performance profile, frame generation and low-latency settings."),
        graphics_advanced_tab->RedLinePage()));

    // 4: Adv. Graphics (Advanced + Extensions)
    adv_graphics_tabs = new QTabWidget(content_stack);
    adv_graphics_tabs->setObjectName(QStringLiteral("RekkaSubTabs"));
    adv_graphics_tabs->addTab(graphics_advanced_tab.get(), tr("Advanced"));
    adv_graphics_tabs->addTab(graphics_extensions_tab.get(), tr("Extensions"));
    content_stack->addWidget(WrapCategoryPage(
        tr("Adv. Graphics"), tr("Accuracy level, shader options, and Vulkan extensions."),
        adv_graphics_tabs));

    // 5: Audio
    content_stack->addWidget(
        WrapCategoryPage(tr("Audio"), tr("Per-game audio engine and volume overrides."),
                         audio_tab.get()));

    // 6: System (System + CPU + Applets)
    system_tabs = new QTabWidget(content_stack);
    system_tabs->setObjectName(QStringLiteral("RekkaSubTabs"));
    system_tabs->addTab(system_tab.get(), tr("System"));
    system_tabs->addTab(cpu_tab.get(), tr("CPU"));
    system_tabs->addTab(applets_tab.get(), tr("Applets"));
    content_stack->addWidget(WrapCategoryPage(
        tr("System"), tr("Memory layout, language, CPU accuracy, and applet overrides."),
        system_tabs));

    // 7: Controls
    content_stack->addWidget(WrapCategoryPage(
        tr("Controls"), tr("Assign per-game controller profiles."), input_tab.get()));

    // 8: Network
    content_stack->addWidget(WrapCategoryPage(
        tr("Network"), tr("Per-game network interface settings."), network_tab.get()));

    body_layout->addWidget(nav_column, 0);
    body_layout->addWidget(content_stack, 1);
    dialog_root->addWidget(body, 1);

    // ---- Footer bar ----
    auto* footer = new QFrame(this);
    footer->setObjectName(QStringLiteral("RekkaDialogFooter"));
    auto* footer_layout = new QHBoxLayout(footer);
    footer_layout->setContentsMargins(20, 12, 20, 12);
    footer_layout->setSpacing(10);

    runtime_note =
        new QLabel(tr("Some settings are only available when a game is not running."), footer);
    runtime_note->setObjectName(QStringLiteral("RekkaPageSubtitle"));
    runtime_note->setVisible(system.IsPoweredOn());
    footer_layout->addWidget(runtime_note, 1);

    cancel_button = new QPushButton(tr("Cancel"), footer);
    cancel_button->setObjectName(QStringLiteral("RekkaSecondaryButton"));
    cancel_button->setAutoDefault(false);
    cancel_button->setCursor(Qt::PointingHandCursor);
    connect(cancel_button, &QPushButton::clicked, this, &QDialog::reject);
    footer_layout->addWidget(cancel_button);

    if (system.IsPoweredOn()) {
        apply_button = new QPushButton(tr("Apply"), footer);
        apply_button->setObjectName(QStringLiteral("RekkaSecondaryButton"));
        apply_button->setAutoDefault(false);
        apply_button->setCursor(Qt::PointingHandCursor);
        connect(apply_button, &QPushButton::clicked, this,
                &ConfigurePerGame::HandleApplyButtonClicked);
        footer_layout->addWidget(apply_button);
    }

    ok_button = new QPushButton(tr("OK"), footer);
    ok_button->setObjectName(QStringLiteral("RekkaSaveButton"));
    ok_button->setDefault(true);
    ok_button->setCursor(Qt::PointingHandCursor);
    connect(ok_button, &QPushButton::clicked, this, &QDialog::accept);
    footer_layout->addWidget(ok_button);

    dialog_root->addWidget(footer, 0);

    setStyleSheet(QStringLiteral(R"(
        QDialog#RekkaPerGameDialog {
            background: #1c1f24;
            color: #f0f2f5;
        }
        QFrame#RekkaSettingsNav {
            background: #16181c;
            border-right: 1px solid #23262e;
        }
        QStackedWidget#RekkaSettingsContent {
            background: #1c1f24;
        }
        QFrame#RekkaDialogFooter {
            background: #16181c;
            border-top: 1px solid #23262e;
        }
        QLabel#RekkaSidebarGameTitle {
            color: #ffffff;
            font-size: 13px;
            font-weight: 700;
            background: transparent;
        }
        QLabel#RekkaSidebarGameSub {
            color: #8f96a3;
            font-size: 11px;
            background: transparent;
        }
        QLineEdit#RekkaSearchInput {
            background: #101215;
            border: 1px solid #282c34;
            border-radius: 7px;
            padding: 0 10px;
            color: #eceff4;
            font-size: 13px;
        }
        QLineEdit#RekkaSearchInput:focus {
            border-color: #ef4444;
        }
        QPushButton#RekkaCategoryButton {
            text-align: left;
            padding: 0 14px;
            min-height: 34px;
            min-width: 0px;
            border: none;
            border-left: 3px solid transparent;
            border-radius: 7px;
            background: transparent;
            color: #aeb4bf;
            font-size: 13px;
            font-weight: 500;
        }
        QPushButton#RekkaCategoryButton:hover {
            background: #20232a;
            color: #eceff4;
        }
        QPushButton#RekkaCategoryButton:checked {
            background: #2f1b1e;
            border-left: 3px solid #e02424;
            color: #ffffff;
            font-weight: 600;
        }
        QLabel#RekkaPageTitle {
            color: #ffffff;
            font-size: 24px;
            font-weight: 700;
            background: transparent;
        }
        QLabel#RekkaPageSubtitle {
            color: #9aa0aa;
            font-size: 12px;
            background: transparent;
        }
        QLabel#RekkaSectionHeader {
            color: #df5353;
            font-weight: 600;
            font-size: 13px;
            background: transparent;
        }
        QLabel#RekkaRowTitle {
            color: #9aa0aa;
            font-size: 12px;
            font-weight: 600;
            background: transparent;
        }
        QLabel#RekkaMetaValue {
            color: #f3f4f6;
            font-size: 13px;
            background: transparent;
        }
        QScrollArea#RekkaPageScroll {
            border: none;
            background: #1c1f24;
        }
        QPushButton#RekkaSaveButton {
            background: #c81515;
            color: #ffffff;
            border: none;
            border-radius: 7px;
            padding: 7px 20px;
            min-width: 72px;
            font-size: 13px;
            font-weight: 600;
        }
        QPushButton#RekkaSaveButton:hover {
            background: #e01d1d;
        }
        QPushButton#RekkaSecondaryButton {
            background: #242830;
            color: #e6e9ef;
            border: 1px solid #323742;
            border-radius: 7px;
            padding: 7px 16px;
            min-width: 72px;
            font-size: 13px;
            font-weight: 500;
        }
        QPushButton#RekkaSecondaryButton:hover {
            background: #2d323c;
            border-color: #424957;
            color: #ffffff;
        }
        QTabWidget#RekkaSubTabs::pane {
            border: none;
            background: #1c1f24;
            padding-top: 8px;
        }
        QTabWidget#RekkaSubTabs QTabBar::tab {
            background: transparent;
            color: #9aa0aa;
            border: none;
            border-bottom: 2px solid transparent;
            padding: 8px 14px;
            font-size: 13px;
            font-weight: 500;
        }
        QTabWidget#RekkaSubTabs QTabBar::tab:hover {
            color: #eceff4;
        }
        QTabWidget#RekkaSubTabs QTabBar::tab:selected {
            color: #ffffff;
            border-bottom: 2px solid #e02424;
            font-weight: 600;
        }
        QComboBox {
            background: #14161a;
            border: 1px solid #282c34;
            border-radius: 7px;
            padding: 5px 28px 5px 10px;
            min-height: 22px;
            color: #f0f2f5;
            font-size: 13px;
        }
        QComboBox:hover {
            border-color: #3a404c;
            background: #181b20;
        }
        QComboBox:focus {
            border-color: #c81515;
        }
        QComboBox::drop-down {
            subcontrol-origin: padding;
            subcontrol-position: center right;
            width: 24px;
            border: none;
            background: transparent;
        }
        QComboBox QAbstractItemView {
            background: #16181c;
            border: 1px solid #2b303a;
            border-radius: 6px;
            color: #f0f2f5;
            selection-background-color: #2f1b1e;
            selection-color: #ffffff;
            outline: none;
        }
        QSpinBox, QDoubleSpinBox {
            background: #14161a;
            border: 1px solid #282c34;
            border-radius: 7px;
            padding: 4px 24px 4px 10px;
            min-height: 22px;
            color: #f0f2f5;
            font-size: 13px;
        }
        QSpinBox:hover, QDoubleSpinBox:hover {
            border-color: #3a404c;
        }
        QSpinBox:focus, QDoubleSpinBox:focus {
            border-color: #c81515;
        }
    )"));
}

QWidget* ConfigurePerGame::BuildOverviewPage() {
    auto* scroll = new QScrollArea(content_stack);
    scroll->setObjectName(QStringLiteral("RekkaPageScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* host = new QWidget(scroll);
    host->setStyleSheet(QStringLiteral("background: #1c1f24;"));
    auto* col = new QVBoxLayout(host);
    col->setContentsMargins(32, 24, 32, 28);
    col->setSpacing(0);

    auto* header_row = new QHBoxLayout();
    header_row->setContentsMargins(0, 0, 0, 20);
    header_row->setSpacing(20);

    overview_icon = new QLabel(host);
    overview_icon->setFixedSize(108, 108);
    overview_icon->setAlignment(Qt::AlignCenter);
    overview_icon->setStyleSheet(
        QStringLiteral("background: #101215; border: 1px solid #262a33; border-radius: 12px;"));
    header_row->addWidget(overview_icon, 0, Qt::AlignTop);

    auto* title_col = new QVBoxLayout();
    title_col->setContentsMargins(0, 4, 0, 0);
    title_col->setSpacing(6);

    auto* page_title = new QLabel(tr("Overview"), host);
    page_title->setObjectName(QStringLiteral("RekkaPageTitle"));
    title_col->addWidget(page_title);

    auto* page_sub =
        new QLabel(tr("Title metadata, build identifier, and file details for this game."), host);
    page_sub->setObjectName(QStringLiteral("RekkaPageSubtitle"));
    page_sub->setWordWrap(true);
    title_col->addWidget(page_sub);
    title_col->addStretch(1);

    header_row->addLayout(title_col, 1);
    col->addLayout(header_row);

    auto* section = new QLabel(tr("Title Information"), host);
    section->setObjectName(QStringLiteral("RekkaSectionHeader"));
    col->addWidget(section);
    col->addSpacing(8);
    col->addWidget(MakeDivider(host));

    display_name = MakeMetaRow(col, host, tr("Name"), true);
    display_developer = MakeMetaRow(col, host, tr("Developer"), true);
    display_version = MakeMetaRow(col, host, tr("Version"), true);
    display_build_id = MakeMetaRow(col, host, tr("Build ID"), true);
    display_build_id->setToolTip(
        tr("The build of the game that runs (with its update). Cheat files are named after its "
           "first 16 characters."));
    display_title_id = MakeMetaRow(col, host, tr("Title ID"), true);
    display_format = MakeMetaRow(col, host, tr("Format"), true);
    display_size = MakeMetaRow(col, host, tr("Size"), true);
    display_filename = MakeMetaRow(col, host, tr("Filename"), false);

    col->addStretch(1);
    scroll->setWidget(host);
    return scroll;
}

QWidget* ConfigurePerGame::WrapCategoryPage(const QString& title, const QString& subtitle,
                                            QWidget* content, bool use_scroll) {
    auto* page = new QWidget(content_stack);
    page->setStyleSheet(QStringLiteral("background: #1c1f24;"));
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(28, 22, 28, 18);
    layout->setSpacing(0);

    auto* heading = new QLabel(title, page);
    heading->setObjectName(QStringLiteral("RekkaPageTitle"));
    layout->addWidget(heading);
    layout->addSpacing(4);

    auto* sub = new QLabel(subtitle, page);
    sub->setObjectName(QStringLiteral("RekkaPageSubtitle"));
    sub->setWordWrap(true);
    layout->addWidget(sub);
    layout->addSpacing(14);
    layout->addWidget(MakeDivider(page));
    layout->addSpacing(12);

    if (use_scroll) {
        auto* scroll = new QScrollArea(page);
        scroll->setObjectName(QStringLiteral("RekkaPageScroll"));
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(content);
        layout->addWidget(scroll, 1);
    } else {
        layout->addWidget(content, 1);
    }

    return page;
}

void ConfigurePerGame::SelectCategory(int index) {
    if (index < 0 || index >= static_cast<int>(category_buttons.size())) {
        return;
    }
    content_stack->setCurrentIndex(index);
    for (int i = 0; i < static_cast<int>(category_buttons.size()); ++i) {
        QSignalBlocker blocker(category_buttons[i]);
        category_buttons[i]->setChecked(i == index);
    }
}

void ConfigurePerGame::FilterCategories(const QString& query) {
    const QString text = query.trimmed();
    const bool filtering = !text.isEmpty();
    int first_visible = -1;
    for (int i = 0; i < static_cast<int>(category_buttons.size()); ++i) {
        const bool match =
            !filtering || category_buttons[i]->text().contains(text, Qt::CaseInsensitive);
        category_buttons[i]->setVisible(match);
        if (match && first_visible < 0) {
            first_visible = i;
        }
    }
    const int current = content_stack->currentIndex();
    if (filtering && current >= 0 && current < static_cast<int>(category_buttons.size()) &&
        !category_buttons[current]->isVisible() && first_visible >= 0) {
        SelectCategory(first_visible);
    }
}

void ConfigurePerGame::ApplyConfiguration() {
    for (const auto tab : *tab_group) {
        tab->ApplyConfiguration();
    }
    addons_tab->ApplyConfiguration();
    input_tab->ApplyConfiguration();
    network_tab->ApplyConfiguration();
    applets_tab->ApplyConfiguration();

    if (Settings::IsDockedMode() && Settings::values.players.GetValue()[0].controller_type ==
                                        Settings::ControllerType::Handheld) {
        Settings::values.use_docked_mode.SetValue(Settings::ConsoleMode::Handheld);
        Settings::values.use_docked_mode.SetGlobal(true);
    }

    system.ApplySettings();
    Settings::LogSettings();

    game_config->SaveAllValues();
}

void ConfigurePerGame::changeEvent(QEvent* event) {
    if (event->type() == QEvent::LanguageChange) {
        RetranslateUI();
    }

    QDialog::changeEvent(event);
}

void ConfigurePerGame::RetranslateUI() {
    setWindowTitle(tr("Properties"));
    if (search_input != nullptr) {
        search_input->setPlaceholderText(tr("Search settings"));
    }
    if (runtime_note != nullptr) {
        runtime_note->setText(tr("Some settings are only available when a game is not running."));
    }
    if (cancel_button != nullptr) {
        cancel_button->setText(tr("Cancel"));
    }
    if (apply_button != nullptr) {
        apply_button->setText(tr("Apply"));
    }
    if (ok_button != nullptr) {
        ok_button->setText(tr("OK"));
    }
}

void ConfigurePerGame::HandleApplyButtonClicked() {
    UISettings::values.configuration_applied = true;
    ApplyConfiguration();
}

void ConfigurePerGame::LoadFromFile(FileSys::VirtualFile file_) {
    file = std::move(file_);
    LoadConfiguration();
}

void ConfigurePerGame::LoadConfiguration() {
    if (file == nullptr) {
        return;
    }

    addons_tab->LoadFromFile(file);

    const QString build_id = ReadBuildId(system, title_id);
    // The first 16 characters, which name the cheat files; the whole id (without its zero
    // padding) when hovered
    display_build_id->setText(build_id.isEmpty() ? QStringLiteral("\u2014") : build_id.left(16));
    if (!build_id.isEmpty()) {
        QString full = build_id;
        while (full.endsWith(QLatin1Char('0')) && full.size() > 16) {
            full.chop(1);
        }
        display_build_id->setToolTip(
            tr("Build ID: %1\nCheat files for it: %2.txt").arg(full, build_id.left(16)));
    }

    display_title_id->setText(
        QStringLiteral("%1").arg(title_id, 16, 16, QLatin1Char{'0'}).toUpper());

    const FileSys::PatchManager pm{title_id, system.GetFileSystemController(),
                                   system.GetContentProvider()};
    const auto control = pm.GetControlMetadata();
    const auto loader = Loader::GetLoader(system, file);

    QString game_name;
    QString game_dev;
    QString game_ver;

    if (control.first != nullptr) {
        game_ver = QString::fromStdString(control.first->GetVersionString());
        game_name = QString::fromStdString(control.first->GetApplicationName());
        game_dev = QString::fromStdString(control.first->GetDeveloperName());
    } else {
        std::string title;
        if (loader->ReadTitle(title) == Loader::ResultStatus::Success) {
            game_name = QString::fromStdString(title);
        }

        FileSys::NACP nacp;
        if (loader->ReadControlData(nacp) == Loader::ResultStatus::Success) {
            game_dev = QString::fromStdString(nacp.GetDeveloperName());
        }

        game_ver = QStringLiteral("1.0.0");
    }

    display_name->setText(game_name.isEmpty() ? QStringLiteral("\u2014") : game_name);
    display_developer->setText(game_dev.isEmpty() ? QStringLiteral("\u2014") : game_dev);
    display_version->setText(game_ver.isEmpty() ? QStringLiteral("\u2014") : game_ver);

    if (!game_name.isEmpty()) {
        setWindowTitle(tr("%1 \u2014 Properties").arg(game_name));
        sidebar_title->setText(game_name);
    }
    QString sub_parts;
    if (!game_ver.isEmpty()) {
        sub_parts = QStringLiteral("v") + game_ver;
    }
    if (!game_dev.isEmpty()) {
        sub_parts =
            sub_parts.isEmpty() ? game_dev : (sub_parts + QStringLiteral(" \u00B7 ") + game_dev);
    }
    sidebar_subtitle->setText(sub_parts);

    QPixmap cover;
    if (control.second != nullptr) {
        const auto bytes = control.second->ReadAllBytes();
        cover.loadFromData(bytes.data(), static_cast<u32>(bytes.size()));
    } else {
        std::vector<u8> bytes;
        if (loader->ReadIcon(bytes) == Loader::ResultStatus::Success) {
            cover.loadFromData(bytes.data(), static_cast<u32>(bytes.size()));
        }
    }

    if (!cover.isNull()) {
        sidebar_icon->setPixmap(MakeRoundedPixmap(cover, 48, 8));
        overview_icon->setPixmap(MakeRoundedPixmap(cover, 108, 12));
    }

    display_filename->setText(QString::fromStdString(file->GetName()));
    display_format->setText(
        QString::fromStdString(Loader::GetFileTypeString(loader->GetFileType())));
    display_size->setText(QtCommon::ReadableByteSize(file->GetSize()));
}
