// SPDX-FileCopyrightText: Copyright 2026 Rekka contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "rekka/render/shader_menu.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <set>
#include <utility>

#include <QColorDialog>
#include <QComboBox>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include "common/logging.h"
#include "common/settings.h"
#include "rekka/shell/rekka_widgets.h"

namespace Fx = VideoCore::Effects;

namespace {

constexpr int NameColumn = 0;
constexpr int TimeColumn = 1;
constexpr int TechniqueRole = Qt::UserRole;
constexpr int FileRole = Qt::UserRole + 1;
constexpr int SliderSteps = 1000;

QString Text(std::string_view text) {
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QString PathText(const std::filesystem::path& path) {
    return Text(Fx::PathToString(path));
}

std::filesystem::path TextPath(const QString& text) {
    const QByteArray utf8 = text.toUtf8();
    return std::filesystem::path{std::u8string{utf8.begin(), utf8.end()}};
}

Fx::TechniqueId IdOf(const QTreeWidgetItem* item) {
    return {item->data(NameColumn, TechniqueRole).toString().toStdString(),
            item->data(NameColumn, FileRole).toString().toStdString()};
}

/// Items of a ui_items annotation are separated by null characters.
QStringList Items(const Fx::fx::uniform& uniform) {
    QStringList result = Text(Fx::AnnotationString(uniform.annotations, "ui_items"))
                             .split(QChar::Null, Qt::KeepEmptyParts);
    while (!result.isEmpty() && result.back().isEmpty()) {
        result.pop_back();
    }
    return result;
}

QLabel* MakeSectionHeader(const QString& text, QWidget* parent) {
    auto* label = new QLabel(text, parent);
    label->setStyleSheet(QStringLiteral(
        "QLabel { color: #d62828; font-size: 12px; font-weight: 600; padding: 14px 0 6px 0;"
        "  background: transparent; }"));
    return label;
}

QWidget* MakeSettingRow(const QString& title, const QString& subtitle, QWidget* control,
                        QWidget* parent, bool show_divider = true) {
    auto* row = new QWidget(parent);
    row->setObjectName(QStringLiteral("SuiteRow"));
    row->setStyleSheet(show_divider
                           ? QStringLiteral("QWidget#SuiteRow { background: transparent;"
                                            "  border-bottom: 1px solid #252931; }")
                           : QStringLiteral("QWidget#SuiteRow { background: transparent; }"));

    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 12, 0, 12);
    layout->setSpacing(18);

    auto* text_col = new QVBoxLayout();
    text_col->setContentsMargins(0, 0, 0, 0);
    text_col->setSpacing(2);

    auto* title_lbl = new QLabel(title, row);
    title_lbl->setTextFormat(Qt::PlainText);
    title_lbl->setStyleSheet(QStringLiteral(
        "QLabel { color: #f0f2f5; font-size: 13px; font-weight: 600; background: transparent; }"));
    text_col->addWidget(title_lbl);

    if (!subtitle.isEmpty()) {
        auto* sub_lbl = new QLabel(subtitle, row);
        sub_lbl->setTextFormat(Qt::PlainText);
        sub_lbl->setWordWrap(true);
        sub_lbl->setStyleSheet(QStringLiteral(
            "QLabel { color: #8b919c; font-size: 11px; background: transparent; }"));
        text_col->addWidget(sub_lbl);
    }

    layout->addLayout(text_col, 1);
    if (control != nullptr) {
        layout->addWidget(control, 0, Qt::AlignVCenter);
    }
    return row;
}

QString ControlPillStyle() {
    return QStringLiteral(
        "QComboBox {"
        "  background: #131519; color: #f0f2f5; border: 1px solid #292d36; border-radius: 7px;"
        "  padding: 5px 26px 5px 12px; min-height: 20px; min-width: 170px; font-size: 12px;"
        "}"
        "QComboBox:hover { border-color: #3a404d; }"
        "QComboBox:focus { border-color: #c81515; }"
        "QComboBox:disabled { color: #59606d; background: #16181c; border-color: #232730; }"
        "QSpinBox, QDoubleSpinBox {"
        "  background: #131519; color: #f0f2f5; border: 1px solid #292d36; border-radius: 7px;"
        "  padding: 4px 26px 4px 10px; min-height: 22px; min-width: 96px; font-size: 12px;"
        "}"
        "QSpinBox:hover, QDoubleSpinBox:hover { border-color: #3a404d; }"
        "QSpinBox:focus, QDoubleSpinBox:focus { border-color: #c81515; }"
        "QSpinBox:disabled, QDoubleSpinBox:disabled {"
        "  color: #59606d; background: #16181c; border-color: #232730;"
        "}");
}

QString NavButtonStyle(bool active) {
    if (active) {
        return QStringLiteral(
            "QPushButton {"
            "  background: #2f1b1e; color: #ffffff; border: none; border-left: 3px solid #c81515;"
            "  border-radius: 6px; padding: 8px 12px; text-align: left; font-size: 13px;"
            "  font-weight: 600; min-width: 0;"
            "}");
    }
    return QStringLiteral(
        "QPushButton {"
        "  background: transparent; color: #a0a6b1; border: none; border-left: 3px solid transparent;"
        "  border-radius: 6px; padding: 8px 12px; text-align: left; font-size: 13px;"
        "  font-weight: 500; min-width: 0;"
        "}"
        "QPushButton:hover { background: #1e2127; color: #f0f2f5; }");
}

} // namespace

ShaderMenu::ShaderMenu(QWidget* parent)
    : QDialog(parent), library{Fx::EffectLibrary::Instance()} {
    setWindowTitle(tr("Graphics Suite"));
    resize(1020, 680);
    setMinimumSize(820, 520);
    setStyleSheet(QStringLiteral("QDialog { background-color: #1c1f24; }"));

    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    root->addWidget(BuildSidebar());

    content_stack = new QStackedWidget(this);
    content_stack->setStyleSheet(QStringLiteral("QStackedWidget { background: #1c1f24; }"));
    content_stack->addWidget(BuildFrameGenPage());
    content_stack->addWidget(BuildShadersPage());

    settings = new QScrollArea(this);
    settings->setWidgetResizable(true);
    settings->setFrameShape(QFrame::NoFrame);
    settings->setStyleSheet(QStringLiteral(
        "QScrollArea { background: #1c1f24; border: none; }"
        "QScrollArea > QWidget > QWidget { background: #1c1f24; }"));
    content_stack->addWidget(settings);

    root->addWidget(content_stack, 1);

    connect(search, &QLineEdit::textChanged, this, &ShaderMenu::FilterList);
    connect(list, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem*, int column) {
        if (!filling && column == NameColumn) {
            StoreTechniques();
        }
    });
    connect(list, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem*, int) {
        if (!filling) {
            SelectSuitePage(2);
            ShowSettings();
        }
    });
    connect(list, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* current) {
        if (!filling && current != nullptr && active_page == 2) {
            ShowSettings();
        }
    });
    connect(list->model(), &QAbstractItemModel::rowsRemoved, this, [this] {
        if (!filling) {
            QTimer::singleShot(0, this, &ShaderMenu::StoreTechniques);
        }
    });
    connect(&tick_timer, &QTimer::timeout, this, &ShaderMenu::Tick);
    save_timer.setSingleShot(true);
    connect(&save_timer, &QTimer::timeout, this, [this] {
        if (!library.SavePreset()) {
            save_timer.start(5000);
        }
    });

    SyncFrameGenControls();
    SelectSuitePage(0);
    ReloadPreset();
}

QWidget* ShaderMenu::BuildSidebar() {
    auto* sidebar = new QWidget(this);
    sidebar->setFixedWidth(256);
    sidebar->setObjectName(QStringLiteral("GraphicsSuiteSidebar"));
    sidebar->setStyleSheet(QStringLiteral(
        "QWidget#GraphicsSuiteSidebar {"
        "  background: #16181c; border-right: 1px solid #232730;"
        "}"));

    auto* layout = new QVBoxLayout(sidebar);
    layout->setContentsMargins(14, 16, 14, 14);
    layout->setSpacing(6);

    search = new QLineEdit(sidebar);
    search->setPlaceholderText(tr("Search effects"));
    search->setClearButtonEnabled(true);
    search->setStyleSheet(QStringLiteral(
        "QLineEdit {"
        "  background: #131519; color: #f0f2f5; border: 1px solid #292d36; border-radius: 7px;"
        "  padding: 6px 10px; font-size: 12px;"
        "}"
        "QLineEdit:focus { border-color: #c81515; }"));
    layout->addWidget(search);
    layout->addSpacing(6);

    nav_framegen = new QPushButton(tr("Frame Generation"), sidebar);
    nav_framegen->setAutoDefault(false);
    nav_framegen->setCursor(Qt::PointingHandCursor);
    connect(nav_framegen, &QPushButton::clicked, this, [this] { SelectSuitePage(0); });
    layout->addWidget(nav_framegen);

    nav_shaders = new QPushButton(tr("Shaders & Presets"), sidebar);
    nav_shaders->setAutoDefault(false);
    nav_shaders->setCursor(Qt::PointingHandCursor);
    connect(nav_shaders, &QPushButton::clicked, this, [this] { SelectSuitePage(1); });
    layout->addWidget(nav_shaders);

    auto* divider = new QFrame(sidebar);
    divider->setFrameShape(QFrame::HLine);
    divider->setStyleSheet(
        QStringLiteral("QFrame { background: #232730; max-height: 1px; border: none; }"));
    layout->addSpacing(4);
    layout->addWidget(divider);
    layout->addSpacing(4);

    auto* effects_header = new QLabel(tr("EFFECTS"), sidebar);
    effects_header->setStyleSheet(QStringLiteral(
        "QLabel { color: #6e7582; font-size: 10px; font-weight: 700; letter-spacing: 0.8px;"
        "  padding: 2px 6px; background: transparent; }"));
    layout->addWidget(effects_header);

    list = new QTreeWidget(sidebar);
    list->setHeaderHidden(true);
    list->setColumnCount(2);
    list->setRootIsDecorated(false);
    list->setDragDropMode(QAbstractItemView::InternalMove);
    list->setDefaultDropAction(Qt::MoveAction);
    list->header()->setStretchLastSection(false);
    list->header()->setSectionResizeMode(NameColumn, QHeaderView::Stretch);
    list->header()->setSectionResizeMode(TimeColumn, QHeaderView::ResizeToContents);
    list->setFrameShape(QFrame::NoFrame);
    list->setIndentation(0);
    list->setStyleSheet(QStringLiteral(
        "QTreeWidget {"
        "  background: transparent; border: none; outline: none; color: #cfd4dc; font-size: 12px;"
        "}"
        "QTreeWidget::item {"
        "  padding: 6px 6px; border-radius: 6px; border: none;"
        "}"
        "QTreeWidget::item:hover { background: #1e2127; color: #ffffff; }"
        "QTreeWidget::item:selected { background: #2f1b1e; color: #ffffff; }"
        "QTreeWidget QScrollBar:vertical {"
        "  background: transparent; width: 6px; margin: 2px 0;"
        "}"
        "QTreeWidget QScrollBar::handle:vertical {"
        "  background: rgba(139, 145, 156, 0.35); border-radius: 3px; min-height: 24px;"
        "}"
        "QTreeWidget QScrollBar::add-line:vertical, QTreeWidget QScrollBar::sub-line:vertical {"
        "  height: 0px;"
        "}"));
    layout->addWidget(list, 1);

    total = new QLabel(sidebar);
    total->setWordWrap(true);
    total->setStyleSheet(QStringLiteral(
        "QLabel { color: #7a818f; font-size: 11px; padding: 4px 4px 0 4px;"
        "  background: transparent; }"));
    layout->addWidget(total);

    return sidebar;
}

QWidget* ShaderMenu::BuildFrameGenPage() {
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setStyleSheet(QStringLiteral(
        "QScrollArea { background: #1c1f24; border: none; }"
        "QScrollArea > QWidget > QWidget { background: #1c1f24; }"));

    auto* host = new QWidget(scroll);
    auto* outer = new QHBoxLayout(host);
    outer->setContentsMargins(40, 32, 40, 32);

    auto* col_widget = new QWidget(host);
    col_widget->setMaximumWidth(680);
    col_widget->setStyleSheet(ControlPillStyle());
    auto* col = new QVBoxLayout(col_widget);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(0);

    auto* title = new QLabel(tr("Frame Generation"), col_widget);
    title->setStyleSheet(QStringLiteral(
        "QLabel { color: #ffffff; font-size: 24px; font-weight: 700; background: transparent; }"));
    col->addWidget(title);

    auto* subtitle = new QLabel(
        tr("Smoothness, target framerate and latency. Changes take effect live in-game."),
        col_widget);
    subtitle->setStyleSheet(QStringLiteral(
        "QLabel { color: #8b919c; font-size: 12px; padding: 4px 0 12px 0;"
        "  background: transparent; }"));
    col->addWidget(subtitle);

    col->addWidget(MakeSectionHeader(tr("Smoothness"), col_widget));

    fg_enabled = new RekkaUI::ToggleSwitch(col_widget);
    col->addWidget(MakeSettingRow(
        tr("Frame generation"),
        tr("Draws extra frames between the real ones using RL-Motion."),
        fg_enabled, col_widget));

    fg_mode = new QComboBox(col_widget);
    fg_mode->addItem(tr("Off"), static_cast<int>(Settings::RLMotionMode::Off));
    fg_mode->addItem(tr("2x (Double)"), static_cast<int>(Settings::RLMotionMode::Double));
    fg_mode->addItem(tr("3x (Triple)"), static_cast<int>(Settings::RLMotionMode::Triple));
    fg_mode->addItem(tr("4x (Quad)"), static_cast<int>(Settings::RLMotionMode::Quadruple));
    fg_mode->addItem(tr("Match Display"), static_cast<int>(Settings::RLMotionMode::MatchDisplay));
    fg_mode->addItem(tr("Dynamic (Target FPS)"),
                     static_cast<int>(Settings::RLMotionMode::TargetFps));
    fg_mode_row = MakeSettingRow(
        tr("Frame generation mode"),
        tr("Pick a fixed multiplier, match your monitor refresh, or dynamically hold a target FPS."),
        fg_mode, col_widget);
    col->addWidget(fg_mode_row);

    fg_target_fps = new QSpinBox(col_widget);
    fg_target_fps->setRange(30, 360);
    fg_target_fps->setSingleStep(5);
    fg_target_fps->setSuffix(tr(" FPS"));
    fg_target_fps->setMinimumWidth(116);
    fg_target_row = MakeSettingRow(
        tr("Target FPS"),
        tr("Adaptive frame generation smoothly varies generated frames to maintain this framerate."),
        fg_target_fps, col_widget);
    col->addWidget(fg_target_row);

    fg_counter = new QComboBox(col_widget);
    fg_counter->addItem(tr("Off"), static_cast<int>(Settings::FrameCounterPosition::Off));
    fg_counter->addItem(tr("Top left"), static_cast<int>(Settings::FrameCounterPosition::TopLeft));
    fg_counter->addItem(tr("Top right"), static_cast<int>(Settings::FrameCounterPosition::TopRight));
    fg_counter->addItem(tr("Bottom left"),
                 static_cast<int>(Settings::FrameCounterPosition::BottomLeft));
    fg_counter->addItem(tr("Bottom right"),
                 static_cast<int>(Settings::FrameCounterPosition::BottomRight));
    col->addWidget(MakeSettingRow(
        tr("Frame counter"),
        tr("Shows real frames / frames with frame generation, such as 60/120. Needs Vulkan."),
        fg_counter, col_widget));

    col->addWidget(MakeSectionHeader(tr("Latency"), col_widget));

    fg_low_latency = new RekkaUI::ToggleSwitch(col_widget);
    col->addWidget(MakeSettingRow(
        tr("Ultra low latency"),
        tr("Shortens the time from button press to picture."),
        fg_low_latency, col_widget, false));

    fg_latency_note = new QLabel(
        tr("Note: Frame generation adds a slight display queue buffer; Ultra low latency trims "
           "extra queuing while keeping motion smooth."),
        col_widget);
    fg_latency_note->setWordWrap(true);
    fg_latency_note->setStyleSheet(QStringLiteral(
        "QLabel { color: #9aa1ae; font-size: 11px; padding: 6px 0 0 0;"
        "  background: transparent; }"));
    col->addWidget(fg_latency_note);

    col->addStretch(1);

    outer->addWidget(col_widget, 1);

    connect(fg_enabled, &QAbstractButton::toggled, this, [this](bool on) {
        if (syncing_fg) {
            return;
        }
        if (!on) {
            Settings::values.rl_motion.SetValue(Settings::RLMotionMode::Off);
            const QSignalBlocker blocker{fg_mode};
            const int idx = fg_mode->findData(static_cast<int>(Settings::RLMotionMode::Off));
            if (idx >= 0) {
                fg_mode->setCurrentIndex(idx);
            }
        } else {
            auto selected =
                static_cast<Settings::RLMotionMode>(fg_mode->currentData().toInt());
            if (selected == Settings::RLMotionMode::Off) {
                selected = Settings::RLMotionMode::TargetFps;
                const QSignalBlocker blocker{fg_mode};
                const int idx =
                    fg_mode->findData(static_cast<int>(Settings::RLMotionMode::TargetFps));
                if (idx >= 0) {
                    fg_mode->setCurrentIndex(idx);
                }
            }
            Settings::values.rl_motion.SetValue(selected);
        }
        RefreshFrameGenVisibility();
        emit FrameGenerationChanged();
    });

    connect(fg_mode, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (syncing_fg || index < 0) {
            return;
        }
        const auto mode = static_cast<Settings::RLMotionMode>(fg_mode->itemData(index).toInt());
        Settings::values.rl_motion.SetValue(mode);
        const bool is_on = (mode != Settings::RLMotionMode::Off);
        {
            const QSignalBlocker blocker{fg_enabled};
            fg_enabled->setChecked(is_on);
        }
        RefreshFrameGenVisibility();
        emit FrameGenerationChanged();
    });

    connect(fg_target_fps, &QSpinBox::valueChanged, this, [this](int value) {
        if (syncing_fg) {
            return;
        }
        Settings::values.rl_motion_target_fps.SetValue(static_cast<u32>(value));
        emit FrameGenerationChanged();
    });

    connect(fg_counter, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (syncing_fg || index < 0) {
            return;
        }
        Settings::values.frame_counter.SetValue(
            static_cast<Settings::FrameCounterPosition>(fg_counter->itemData(index).toInt()));
        emit FrameGenerationChanged();
    });

    connect(fg_low_latency, &QAbstractButton::toggled, this, [this](bool on) {
        if (syncing_fg) {
            return;
        }
        Settings::values.rl_low_latency.SetValue(on);
        RefreshFrameGenVisibility();
        emit FrameGenerationChanged();
    });

    scroll->setWidget(host);
    return scroll;
}

QWidget* ShaderMenu::BuildShadersPage() {
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setStyleSheet(QStringLiteral(
        "QScrollArea { background: #1c1f24; border: none; }"
        "QScrollArea > QWidget > QWidget { background: #1c1f24; }"));

    auto* host = new QWidget(scroll);
    auto* outer = new QHBoxLayout(host);
    outer->setContentsMargins(40, 32, 40, 32);

    auto* col_widget = new QWidget(host);
    col_widget->setMaximumWidth(680);
    col_widget->setStyleSheet(ControlPillStyle());
    auto* col = new QVBoxLayout(col_widget);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(0);

    auto* title = new QLabel(tr("Shaders & Presets"), col_widget);
    title->setStyleSheet(QStringLiteral(
        "QLabel { color: #ffffff; font-size: 24px; font-weight: 700; background: transparent; }"));
    col->addWidget(title);

    auto* subtitle = new QLabel(
        tr("Post-processing effects and ReShade presets. Select an effect on the left to tune it."),
        col_widget);
    subtitle->setStyleSheet(QStringLiteral(
        "QLabel { color: #8b919c; font-size: 12px; padding: 4px 0 12px 0;"
        "  background: transparent; }"));
    col->addWidget(subtitle);

    renderer_note = new QLabel(tr("Shaders need the Vulkan renderer. Choose it in the graphics "
                                  "settings, then start the game again."),
                               col_widget);
    renderer_note->setWordWrap(true);
    renderer_note->setStyleSheet(QStringLiteral(
        "QLabel { background: #2f1b1e; color: #f5b5b5; border: 1px solid #6b2228;"
        "  border-radius: 7px; padding: 10px 12px; margin-bottom: 10px; font-size: 12px; }"));
    renderer_note->hide();
    col->addWidget(renderer_note);

    col->addWidget(MakeSectionHeader(tr("Post-processing"), col_widget));

    enabled = new RekkaUI::ToggleSwitch(col_widget);
    col->addWidget(MakeSettingRow(
        tr("Shaders on"),
        tr("Draws checked ReShade effects over the finished picture."),
        enabled, col_widget));

    keep_hud = new RekkaUI::ToggleSwitch(col_widget);
    col->addWidget(MakeSettingRow(
        tr("Leave the HUD alone"),
        tr("Effects do not touch hearts, maps and text in games that draw them over the frame."),
        keep_hud, col_widget));

    scope = new QComboBox(col_widget);
    scope->addItems({tr("Settings for all games"), tr("Settings for this game only")});
    col->addWidget(MakeSettingRow(
        tr("Preset scope"),
        tr("Share shader settings across games or keep a dedicated preset for the current game."),
        scope, col_widget));

    col->addWidget(MakeSectionHeader(tr("Preset files"), col_widget));

    auto* btn_wrap = new QWidget(col_widget);
    auto* btn_row = new QHBoxLayout(btn_wrap);
    btn_row->setContentsMargins(0, 12, 0, 12);
    btn_row->setSpacing(10);

    auto* load = new QPushButton(tr("Load preset..."), btn_wrap);
    auto* save_as = new QPushButton(tr("Save preset as..."), btn_wrap);
    auto* folder = new QPushButton(tr("Open shader folder"), btn_wrap);
    folder->setToolTip(tr("Put ReShade shaders (.fx) here, then press Reload."));
    auto* reload = new QPushButton(tr("Reload"), btn_wrap);
    for (auto* button : {load, save_as, folder, reload}) {
        button->setAutoDefault(false);
        btn_row->addWidget(button);
    }
    btn_row->addStretch(1);
    col->addWidget(btn_wrap);

    messages = new QPlainTextEdit(col_widget);
    messages->setReadOnly(true);
    messages->setMaximumHeight(140);
    messages->setStyleSheet(QStringLiteral(
        "QPlainTextEdit { background: #131519; color: #c7ccd6; border: 1px solid #292d36;"
        "  border-radius: 7px; padding: 8px; font-family: Consolas, monospace; font-size: 11px; }"));
    messages->hide();
    col->addWidget(messages);

    col->addStretch(1);

    outer->addWidget(col_widget, 1);

    connect(enabled, &QAbstractButton::toggled, this, [this](bool on) {
        library.SetEnabled(on);
        QueueSave();
    });
    connect(keep_hud, &QAbstractButton::toggled, this, [this](bool on) {
        library.SetKeepHud(on);
        QueueSave();
    });
    connect(scope, &QComboBox::activated, this, [this](int index) {
        library.SetGamePreset(index == 1);
        ReloadPreset();
    });
    connect(load, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getOpenFileName(this, tr("Load preset"), {},
                                                       tr("ReShade preset (*.ini)"));
        if (path.isEmpty()) {
            return;
        }
        if (!library.LoadPreset(TextPath(path))) {
            QMessageBox::warning(this, tr("Graphics Suite"), tr("Could not read that preset."));
            return;
        }
        QueueSave();
        ReloadPreset();
    });
    connect(save_as, &QPushButton::clicked, this, [this] {
        auto path = QFileDialog::getSaveFileName(this, tr("Save preset as"), {},
                                                 tr("ReShade preset (*.ini)"));
        if (path.isEmpty()) {
            return;
        }
        if (!path.endsWith(QStringLiteral(".ini"), Qt::CaseInsensitive)) {
            path += QStringLiteral(".ini");
        }
        if (!library.ExportPreset(TextPath(path))) {
            QMessageBox::warning(this, tr("Graphics Suite"), tr("Could not write that preset."));
        }
    });
    connect(folder, &QPushButton::clicked, this, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(PathText(library.UserDirectory())));
    });
    connect(reload, &QPushButton::clicked, this, [this] {
        library.Reload();
        StartScan(true);
    });

    scroll->setWidget(host);
    return scroll;
}

void ShaderMenu::SelectSuitePage(int page_index) {
    active_page = page_index;
    content_stack->setCurrentIndex(page_index);
    nav_framegen->setStyleSheet(NavButtonStyle(page_index == 0));
    nav_shaders->setStyleSheet(NavButtonStyle(page_index == 1));
    if (page_index != 2) {
        const QSignalBlocker blocker{list};
        list->clearSelection();
    }
}

void ShaderMenu::SyncFrameGenControls() {
    syncing_fg = true;
    const auto mode = Settings::values.rl_motion.GetValue();
    const bool fg_on = (mode != Settings::RLMotionMode::Off);
    const u32 target = Settings::values.rl_motion_target_fps.GetValue();
    const bool low_lat = Settings::values.rl_low_latency.GetValue();

    fg_enabled->setChecked(fg_on);
    const int idx = fg_mode->findData(static_cast<int>(mode));
    fg_mode->setCurrentIndex(idx >= 0 ? idx : 0);
    fg_target_fps->setValue(static_cast<int>(std::clamp<u32>(target, 30, 360)));
    fg_counter->setCurrentIndex(fg_counter->findData(
        static_cast<int>(Settings::values.frame_counter.GetValue())));
    fg_low_latency->setChecked(low_lat);
    syncing_fg = false;
    RefreshFrameGenVisibility();
}

void ShaderMenu::RefreshFrameGenVisibility() {
    const bool on = fg_enabled->isChecked();
    const auto mode = static_cast<Settings::RLMotionMode>(fg_mode->currentData().toInt());
    fg_mode_row->setVisible(on);
    fg_target_row->setVisible(on && mode == Settings::RLMotionMode::TargetFps);
    fg_latency_note->setVisible(on && fg_low_latency->isChecked());
}

ShaderMenu::~ShaderMenu() {
    save_timer.stop();
    library.SavePreset();
}

void ShaderMenu::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    SyncFrameGenControls();
    renderer_note->setVisible(Settings::values.renderer_backend.GetValue() !=
                              Settings::RendererBackend::Vulkan);
    tick_timer.start(100);
    StartScan(false);
}

void ShaderMenu::hideEvent(QHideEvent* event) {
    QDialog::hideEvent(event);
    tick_timer.stop();
    save_timer.stop();
    if (!library.SavePreset()) {
        QueueSave();
    }
}

void ShaderMenu::Tick() {
    using namespace std::chrono_literals;
    if (scan.valid() && scan.wait_for(0s) == std::future_status::ready) {
        FinishScan();
    }
    if (library.StructureRevision() != seen_revision) {
        ReloadPreset();
        StartScan(true);
    }
    {
        const QSignalBlocker blocker{enabled};
        enabled->setChecked(library.GetPreset().enabled);
    }
    if (++ticks % 5 == 0) {
        ShowTimings();
        const auto text = Text(library.Messages() + scan_messages).trimmed();
        if (messages->toPlainText() != text) {
            messages->setPlainText(text);
            messages->setVisible(!text.isEmpty());
        }
    }
    if (ticks % 10 == 0) {
        std::set<std::filesystem::path> paths;
        for (const auto& id : library.GetPreset().techniques) {
            if (const auto it = effects.find(id.file); it != effects.end()) {
                paths.insert(it->second->dependencies.begin(), it->second->dependencies.end());
            }
        }
        library.CheckForChanges({paths.begin(), paths.end()});
    }
}

void ShaderMenu::StartScan(bool force) {
    if (scan.valid()) {
        scan_again |= force;
        return;
    }
    if (!force && !effects.empty()) {
        return;
    }
    if (effects.empty()) {
        total->setText(tr("Reading effects..."));
    }
    library.Rescan();
    seen_revision = library.StructureRevision();
    scan = std::async(std::launch::async, [&source = library] {
        std::map<std::string, Compiled> result;
        const auto preset = source.GetPreset();
        for (const auto& path : source.Files()) {
            try {
                const auto name = Fx::PathToString(path.filename());
                if (!result.contains(name)) {
                    result.emplace(
                        name, Fx::CompileEffect(path, source.OptionsFor(preset, name), false));
                }
            } catch (const std::exception& exception) {
                LOG_ERROR(Render, "Skipping an effect file: {}", exception.what());
            }
        }
        return result;
    });
}

void ShaderMenu::FinishScan() {
    effects = scan.get();
    scan_messages.clear();
    for (const auto& [name, effect] : effects) {
        if (!effect->valid) {
            scan_messages += '\n' + name + ":\n" + effect->messages;
        }
    }
    FillList();
    if (std::exchange(scan_again, false)) {
        StartScan(true);
    }
}

void ShaderMenu::ReloadPreset() {
    seen_revision = library.StructureRevision();
    const bool has_game = library.ProgramId() != 0;
    {
        const QSignalBlocker blocker{scope};
        scope->setEnabled(has_game);
        scope->setCurrentIndex(library.HasGamePreset() ? 1 : 0);
    }
    {
        const QSignalBlocker blocker{enabled};
        enabled->setChecked(library.GetPreset().enabled);
    }
    {
        const QSignalBlocker blocker{keep_hud};
        keep_hud->setChecked(library.KeepsHud());
    }
    FillList();
}

void ShaderMenu::FillList() {
    const Fx::TechniqueId selected =
        list->currentItem() ? IdOf(list->currentItem()) : Fx::TechniqueId{};
    const auto preset = library.GetPreset();
    filling = true;
    list->clear();

    std::set<Fx::TechniqueId> added;
    const auto add = [&](const Fx::TechniqueId& id, const Compiled& effect, bool on) {
        if (!added.insert(id).second) {
            return;
        }
        QString label = Text(id.technique);
        QString tooltip = Text(id.file);
        bool found = false;
        if (effect) {
            for (const auto& technique : effect->module.techniques) {
                if (technique.name != id.technique) {
                    continue;
                }
                found = true;
                if (!on && Fx::AnnotationNumber(technique.annotations, "hidden") != 0.0) {
                    return;
                }
                label = Text(Fx::AnnotationString(technique.annotations, "ui_label", id.technique));
                const auto tip = Text(Fx::AnnotationString(technique.annotations, "ui_tooltip"));
                if (!tip.isEmpty()) {
                    tooltip = tip + QStringLiteral("\n\n") + tooltip;
                }
            }
        }
        if (!found && !effects.empty()) {
            label += tr(" (missing)");
        }
        auto* item = new QTreeWidgetItem(list, {label, QString{}});
        item->setData(NameColumn, TechniqueRole, Text(id.technique));
        item->setData(NameColumn, FileRole, Text(id.file));
        item->setToolTip(NameColumn, tooltip);
        item->setFlags((item->flags() | Qt::ItemIsUserCheckable | Qt::ItemIsDragEnabled) &
                       ~Qt::ItemIsDropEnabled);
        item->setCheckState(NameColumn, on ? Qt::Checked : Qt::Unchecked);
        item->setTextAlignment(TimeColumn, Qt::AlignRight | Qt::AlignVCenter);
        item->setForeground(TimeColumn, QColor(0x8b, 0x91, 0x9c));
        if (id == selected) {
            list->setCurrentItem(item);
        }
    };
    const auto find = [&](const std::string& file) {
        const auto it = effects.find(file);
        return it != effects.end() ? it->second : Compiled{};
    };
    for (const auto& id : preset.techniques) {
        add(id, find(id.file), true);
    }
    for (const auto& path : library.Files()) {
        const auto file = Fx::PathToString(path.filename());
        if (const auto effect = find(file)) {
            for (const auto& technique : effect->module.techniques) {
                add({technique.name, file}, effect, false);
            }
        }
    }
    if (active_page != 2) {
        list->clearSelection();
    }
    filling = false;
    FilterList();
    ShowTimings();
    if (active_page == 2) {
        ShowSettings();
    }
}

void ShaderMenu::FilterList() {
    const QString text = search->text().trimmed();
    for (int i = 0; i < list->topLevelItemCount(); ++i) {
        auto* item = list->topLevelItem(i);
        const bool match = item->text(NameColumn).contains(text, Qt::CaseInsensitive) ||
                           item->toolTip(NameColumn).contains(text, Qt::CaseInsensitive);
        item->setHidden(!match);
    }
}

void ShaderMenu::ShowTimings() {
    std::map<Fx::TechniqueId, double> times;
    double sum = 0.0;
    if (library.IsActive()) {
        for (const auto& timing : library.Timings()) {
            times[timing.id] += timing.milliseconds;
            sum += timing.milliseconds;
        }
    }
    filling = true;
    for (int i = 0; i < list->topLevelItemCount(); ++i) {
        auto* item = list->topLevelItem(i);
        const auto it = times.find(IdOf(item));
        item->setText(TimeColumn, it != times.end()
                                      ? tr("%1 ms").arg(it->second, 0, 'f', 2)
                                      : QString{});
    }
    filling = false;
    if (effects.empty()) {
        return;
    }
    total->setText(times.empty()
                       ? tr("Tick an effect to switch it on. Drag to reorder.")
                       : tr("All effects: %1 ms / frame").arg(sum, 0, 'f', 2));
}

void ShaderMenu::Edit(const std::function<void(Fx::Preset&)>& change) {
    if (!library.EditPreset(seen_revision, change)) {
        return;
    }
    ++seen_revision;
    QueueSave();
}

void ShaderMenu::StoreTechniques() {
    std::vector<Fx::TechniqueId> techniques;
    for (int i = 0; i < list->topLevelItemCount(); ++i) {
        const auto* item = list->topLevelItem(i);
        if (item->checkState(NameColumn) == Qt::Checked) {
            techniques.push_back(IdOf(item));
        }
    }
    Edit([&](Fx::Preset& preset) { preset.techniques = std::move(techniques); });
}

void ShaderMenu::QueueSave() {
    save_timer.start(500);
}

std::vector<double> ShaderMenu::CurrentValue(const std::string& file,
                                             const Fx::fx::uniform& uniform) const {
    auto result = Fx::DefaultValue(uniform);
    const auto preset = library.GetPreset();
    if (const auto it = preset.values.find(file); it != preset.values.end()) {
        if (const auto value = it->second.find(uniform.name); value != it->second.end()) {
            std::copy_n(value->second.begin(), (std::min)(value->second.size(), result.size()),
                        result.begin());
        }
    }
    return result;
}

void ShaderMenu::ShowSettings() {
    const int scroll_pos = settings->verticalScrollBar()->value();
    auto* host = new QWidget;
    auto* outer = new QHBoxLayout(host);
    outer->setContentsMargins(40, 32, 40, 32);

    auto* col_widget = new QWidget(host);
    col_widget->setMaximumWidth(680);
    col_widget->setStyleSheet(ControlPillStyle());
    auto* col = new QVBoxLayout(col_widget);
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(0);

    const auto* item = list->currentItem();
    const std::string file =
        item ? item->data(NameColumn, FileRole).toString().toStdString() : std::string{};
    const auto it = effects.find(file);
    if (it != effects.end()) {
        const Compiled effect = it->second;

        auto* title = new QLabel(item->text(NameColumn), col_widget);
        title->setTextFormat(Qt::PlainText);
        title->setStyleSheet(QStringLiteral(
            "QLabel { color: #ffffff; font-size: 24px; font-weight: 700;"
            "  background: transparent; }"));
        col->addWidget(title);

        auto* sub = new QLabel(Text(file), col_widget);
        sub->setTextFormat(Qt::PlainText);
        sub->setStyleSheet(QStringLiteral(
            "QLabel { color: #8b919c; font-size: 12px; padding: 4px 0 12px 0;"
            "  background: transparent; }"));
        col->addWidget(sub);

        std::map<std::string, QVBoxLayout*> groups;
        const auto get_group = [&](const std::string& category) {
            auto& grp = groups[category];
            if (!grp) {
                col->addWidget(MakeSectionHeader(
                    category.empty() ? tr("Parameters") : Text(category), col_widget));
                auto* container = new QWidget(col_widget);
                grp = new QVBoxLayout(container);
                grp->setContentsMargins(0, 0, 0, 0);
                grp->setSpacing(0);
                col->addWidget(container);
            }
            return grp;
        };

        for (const auto& uniform : effect->module.uniforms) {
            if (Fx::FindAnnotation(uniform.annotations, "source") ||
                Fx::AnnotationNumber(uniform.annotations, "hidden") != 0.0 ||
                !uniform.type.is_numeric() || uniform.type.is_array() || uniform.type.is_matrix()) {
                continue;
            }
            AddUniformRow(get_group(Fx::AnnotationString(uniform.annotations, "ui_category")), file,
                          uniform);
        }

        if (!effect->used_definitions.empty()) {
            col->addWidget(MakeSectionHeader(tr("Advanced (rebuilds the effect)"), col_widget));
            auto* def_container = new QWidget(col_widget);
            auto* def_layout = new QVBoxLayout(def_container);
            def_layout->setContentsMargins(0, 0, 0, 0);
            def_layout->setSpacing(0);
            AddDefinitionRows(def_layout, effect);
            col->addWidget(def_container);
        }

        col->addSpacing(18);
        auto* reset = new QPushButton(tr("Reset to defaults"), col_widget);
        reset->setAutoDefault(false);
        connect(reset, &QPushButton::clicked, this, [this, file] {
            library.ResetValues(file);
            QueueSave();
            QTimer::singleShot(0, this, &ShaderMenu::ShowSettings);
        });
        col->addWidget(reset, 0, Qt::AlignLeft);
    } else {
        auto* empty = new QLabel(
            tr("Select an effect from the left sidebar to adjust its parameters."), col_widget);
        empty->setStyleSheet(QStringLiteral(
            "QLabel { color: #8b919c; font-size: 13px; background: transparent; }"));
        col->addWidget(empty);
    }

    col->addStretch(1);
    outer->addWidget(col_widget, 1);

    settings->setWidget(host);
    settings->verticalScrollBar()->setValue(scroll_pos);
}

void ShaderMenu::AddUniformRow(QVBoxLayout* layout, const std::string& file,
                               const Fx::fx::uniform& uniform) {
    const auto& notes = uniform.annotations;
    const std::string name = uniform.name;
    const std::string kind = Fx::AnnotationString(notes, "ui_type");
    const QString label = Text(Fx::AnnotationString(notes, "ui_label", name));
    const QString tooltip = Text(Fx::AnnotationString(notes, "ui_tooltip"));
    const auto note_text = Text(Fx::AnnotationString(notes, "ui_text"));
    if (!note_text.isEmpty()) {
        auto* note = new QLabel(note_text);
        note->setWordWrap(true);
        note->setTextFormat(Qt::PlainText);
        note->setStyleSheet(QStringLiteral(
            "QLabel { color: #8b919c; font-size: 11px; padding: 6px 0;"
            "  background: transparent; }"));
        layout->addWidget(note);
    }

    auto value = std::make_shared<std::vector<double>>(CurrentValue(file, uniform));
    const auto store = [this, file, name, value] {
        library.SetValue(file, name, *value);
        QueueSave();
    };

    auto* control_wrap = new QWidget;
    auto* control_layout = new QHBoxLayout(control_wrap);
    control_layout->setContentsMargins(0, 0, 0, 0);
    control_layout->setSpacing(10);

    const QStringList items = Items(uniform);
    if (uniform.type.is_boolean()) {
        for (size_t i = 0; i < value->size(); ++i) {
            auto* sw = new RekkaUI::ToggleSwitch(control_wrap);
            sw->setChecked((*value)[i] != 0.0);
            connect(sw, &QAbstractButton::toggled, this, [value, store, i](bool on) {
                (*value)[i] = on ? 1.0 : 0.0;
                store();
            });
            control_layout->addWidget(sw);
        }
    } else if (!items.isEmpty() && value->size() == 1) {
        auto* box = new QComboBox(control_wrap);
        box->addItems(items);
        box->setCurrentIndex(static_cast<int>((*value)[0]));
        connect(box, &QComboBox::activated, this, [value, store](int index) {
            (*value)[0] = index;
            store();
        });
        control_layout->addWidget(box);
    } else if (kind == "color" && uniform.type.is_floating_point() && value->size() >= 3) {
        auto* button = new QPushButton(control_wrap);
        button->setAutoDefault(false);
        button->setMinimumWidth(110);
        const auto color = [value] {
            const auto part = [&](size_t i) {
                return static_cast<float>(std::clamp((*value)[i], 0.0, 1.0));
            };
            return QColor::fromRgbF(part(0), part(1), part(2), value->size() > 3 ? part(3) : 1.0f);
        };
        const auto paint = [button, color] {
            button->setText(color().name());
            button->setStyleSheet(
                QStringLiteral("QPushButton { background-color: %1; color: %2;"
                               "  border: 1px solid #3a404d; border-radius: 7px;"
                               "  padding: 5px 12px; }")
                    .arg(color().name(), color().lightnessF() > 0.5 ? QStringLiteral("#111316")
                                                                    : QStringLiteral("#ffffff")));
        };
        paint();
        connect(button, &QPushButton::clicked, this, [button, value, store, color, paint] {
            auto* dialog = new QColorDialog(color(), button);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setOption(QColorDialog::ShowAlphaChannel, value->size() > 3);
            const auto before = *value;
            const auto apply = [value, store, paint](const QColor& next) {
                (*value)[0] = next.redF();
                (*value)[1] = next.greenF();
                (*value)[2] = next.blueF();
                if (value->size() > 3) {
                    (*value)[3] = next.alphaF();
                }
                paint();
                store();
            };
            connect(dialog, &QColorDialog::currentColorChanged, button, apply);
            connect(dialog, &QDialog::rejected, button, [value, store, paint, before] {
                *value = before;
                paint();
                store();
            });
            dialog->open();
        });
        control_layout->addWidget(button);
    } else {
        const bool whole = !uniform.type.is_floating_point();
        const bool ranged = Fx::FindAnnotation(notes, "ui_min") &&
                            Fx::FindAnnotation(notes, "ui_max");
        auto* column = new QVBoxLayout;
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(6);
        control_layout->addLayout(column);
        for (size_t i = 0; i < value->size(); ++i) {
            const double low = Fx::AnnotationNumber(
                notes, "ui_min", whole ? (uniform.type.is_signed() ? -2147483648.0 : 0.0) : -1e6,
                i);
            const double high =
                Fx::AnnotationNumber(notes, "ui_max", whole ? 2147483647.0 : 1e6, i);
            const double fallback = whole ? 1.0 : ranged ? (high - low) / 100.0 : 0.01;
            double step = Fx::AnnotationNumber(notes, "ui_step", fallback);
            if (!(step > 0.0)) {
                step = fallback > 0.0 ? fallback : 0.01;
            }
            auto* line = new QHBoxLayout;
            line->setContentsMargins(0, 0, 0, 0);
            line->setSpacing(10);

            auto* spin = new QDoubleSpinBox(control_wrap);
            spin->setDecimals(
                whole ? 0
                      : std::clamp(static_cast<int>(std::ceil(-std::log10(step) - 0.01)), 2, 6));
            spin->setRange(low, high);
            spin->setSingleStep(step);
            spin->setValue((*value)[i]);
            spin->setKeyboardTracking(false);
            spin->setMinimumWidth(96);

            QSlider* slider = nullptr;
            if (ranged && high > low) {
                slider = new QSlider(Qt::Horizontal, control_wrap);
                slider->setMinimumWidth(140);
                slider->setRange(0, whole ? static_cast<int>((std::min)(high - low, 1e6))
                                          : SliderSteps);
                const double scale = slider->maximum() / (high - low);
                slider->setValue(static_cast<int>(std::lround(((*value)[i] - low) * scale)));
                line->addWidget(slider, 1);
                connect(slider, &QSlider::valueChanged, spin,
                        [spin, low, scale, step](int position) {
                            const double raw = position / scale;
                            spin->setValue(low + std::round(raw / step) * step);
                        });
            }
            line->addWidget(spin, 0);
            connect(spin, &QDoubleSpinBox::valueChanged, this,
                    [value, store, slider, low, high, i](double next) {
                        if (slider) {
                            const QSignalBlocker blocker{slider};
                            slider->setValue(static_cast<int>(
                                std::lround((next - low) * slider->maximum() / (high - low))));
                        }
                        (*value)[i] = next;
                        store();
                    });
            column->addLayout(line);
        }
    }

    auto* row = MakeSettingRow(label, tooltip, control_wrap, nullptr);
    row->setEnabled(Fx::AnnotationNumber(notes, "noedit") == 0.0);
    if (!tooltip.isEmpty()) {
        row->setToolTip(tooltip);
    }
    layout->addWidget(row);
}

void ShaderMenu::AddDefinitionRows(QVBoxLayout* layout, const Compiled& effect) {
    const auto preset = library.GetPreset();
    const auto file_it = preset.file_definitions.find(effect->file_name);
    for (const auto& [name, fallback] : effect->used_definitions) {
        std::string value = fallback;
        if (file_it != preset.file_definitions.end()) {
            for (const auto& [key, text] : file_it->second) {
                if (key == name) {
                    value = text;
                }
            }
        }
        auto* edit = new QLineEdit(Text(value));
        edit->setMinimumWidth(160);
        connect(edit, &QLineEdit::editingFinished, this,
                [this, edit, file = effect->file_name, key = name, before = Text(value)] {
                    if (edit->text() == before) {
                        return;
                    }
                    const auto next = edit->text().trimmed().toStdString();
                    Edit([&](Fx::Preset& target) {
                        auto& definitions = target.file_definitions[file];
                        std::erase_if(definitions,
                                      [&](const auto& pair) { return pair.first == key; });
                        if (!next.empty()) {
                            definitions.emplace_back(key, next);
                        }
                    });
                    StartScan(true);
                });
        layout->addWidget(MakeSettingRow(Text(name), QString{}, edit, nullptr));
    }
}
