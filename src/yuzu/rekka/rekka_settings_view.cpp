// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu/rekka/rekka_settings_view.h"

#include "yuzu/configuration/shared_widget.h"
#include "yuzu/rekka/rekka_widgets.h"

#include <array>

#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QVBoxLayout>

#include "common/settings.h"
#include "common/settings_enums.h"
#include "core/core.h"
#include "qt_common/config/uisettings.h"
#include "yuzu/configuration/configure_applets.h"
#include "yuzu/configuration/configure_audio.h"
#include "yuzu/configuration/configure_cpu.h"
#include "yuzu/configuration/configure_debug_tab.h"
#include "yuzu/configuration/configure_filesystem.h"
#include "yuzu/configuration/configure_general.h"
#include "yuzu/configuration/configure_graphics.h"
#include "yuzu/configuration/configure_graphics_advanced.h"
#include "yuzu/configuration/configure_graphics_extensions.h"
#include "yuzu/configuration/configure_hotkeys.h"
#include "yuzu/configuration/configure_input.h"
#include "yuzu/configuration/configure_network.h"
#include "yuzu/configuration/configure_profile_manager.h"
#include "yuzu/configuration/configure_system.h"
#include "yuzu/configuration/configure_ui.h"
#include "yuzu/configuration/configure_web.h"
#include "yuzu/hotkeys.h"

namespace {
constexpr int kNavWidth = 224;
constexpr int kCategoryHeight = 38;
constexpr int kMaxContentWidth = 980;
} // namespace

namespace RekkaUI {

SettingsView::SettingsView(Core::System& system_, HotkeyRegistry& registry_,
                           InputCommon::InputSubsystem* input_subsystem_,
                           std::vector<VkDeviceInfo::Record>& vk_device_records_, QWidget* parent)
    : QWidget(parent), system(system_), registry(registry_), input_subsystem(input_subsystem_),
      vk_device_records(vk_device_records_),
      builder(std::make_unique<ConfigurationShared::Builder>(this, !system_.IsPoweredOn())) {
    setObjectName(QStringLiteral("RekkaSettingsView"));
    legacy_built[0] = true;

    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    BuildNavColumn();
    BuildContentStack();

    root->addWidget(nav_column);
    root->addWidget(content_stack, 1);

    setStyleSheet(QStringLiteral(R"(
        QFrame#RekkaSettingsNav {
            background: #16181c;
            border-right: 1px solid #23262e;
        }
        QStackedWidget#RekkaSettingsContent, QWidget#RekkaSettingsPage {
            background: #1c1f24;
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
            min-width: 0px;
            min-height: 34px;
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
        QPushButton#RekkaCategoryButton:focus {
            background: #282c34;
            color: #ffffff;
        }
        QPushButton#RekkaCategoryButton:checked {
            background: #2f1b1e;
            border-left: 3px solid #e02424;
            color: #ffffff;
            font-weight: 600;
        }
        QLabel#RekkaSectionHeader {
            color: #df5353;
            font-weight: 600;
            font-size: 13px;
            background: transparent;
        }
        QLabel#RekkaPageTitle {
            color: #ffffff;
            font-size: 28px;
            font-weight: 700;
            background: transparent;
        }
        QLabel#RekkaPageSubtitle {
            color: #9aa0aa;
            font-size: 13px;
            background: transparent;
        }
        QLabel#RekkaRowTitle {
            color: #f3f4f6;
            font-size: 13px;
            font-weight: 600;
            background: transparent;
        }
        QLabel#RekkaRowDesc {
            color: #9aa0aa;
            font-size: 12px;
            background: transparent;
        }
        QLabel#RekkaWarning {
            color: #ef4444;
            font-size: 12px;
            padding-top: 6px;
            padding-bottom: 6px;
            background: transparent;
        }
        QPushButton#RekkaSaveButton {
            background: #c81515;
            color: #ffffff;
            border: none;
            border-radius: 7px;
            padding: 7px 16px;
            min-width: 0px;
            font-size: 13px;
            font-weight: 600;
        }
        QPushButton#RekkaSaveButton:hover {
            background: #e01d1d;
        }
        QScrollArea#RekkaPerfScroll {
            border: none;
            background: #1c1f24;
        }
        QComboBox {
            background: #14161a;
            border: 1px solid #282c34;
            border-radius: 7px;
            padding: 6px 28px 6px 12px;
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
        QSpinBox {
            background: #14161a;
            border: 1px solid #282c34;
            border-radius: 7px;
            padding: 5px 10px;
            min-height: 22px;
            color: #f0f2f5;
            font-size: 13px;
        }
        QSpinBox:hover {
            border-color: #3a404c;
        }
        QSpinBox:focus {
            border-color: #c81515;
        }
    )"));

    UpdateNavButton(0);
    SyncFromSettings();
}

SettingsView::~SettingsView() = default;

void SettingsView::BuildNavColumn() {
    nav_column = new QFrame(this);
    nav_column->setObjectName(QStringLiteral("RekkaSettingsNav"));
    nav_column->setFixedWidth(kNavWidth);

    auto* nav_layout = new QVBoxLayout(nav_column);
    nav_layout->setContentsMargins(14, 16, 14, 12);
    nav_layout->setSpacing(4);

    search_input = new QLineEdit(nav_column);
    search_input->setObjectName(QStringLiteral("RekkaSearchInput"));
    search_input->setPlaceholderText(tr("Search settings"));
    search_input->setClearButtonEnabled(true);
    search_input->setFixedHeight(34);
    nav_layout->addWidget(search_input);
    nav_layout->addSpacing(8);

    const QStringList categories{
        tr("Performance"),     tr("Picture"),   tr("Sound"),      tr("Controllers"),
        tr("Console"),         tr("Games and files"), tr("Rekka app"), tr("Hotkeys"),
        tr("Game fixes"),      tr("Developer"),
    };

    for (int i = 0; i < categories.size(); ++i) {
        auto* btn = new QPushButton(categories[i], nav_column);
        btn->setObjectName(QStringLiteral("RekkaCategoryButton"));
        btn->setCheckable(true);
        btn->setFixedHeight(kCategoryHeight);
        btn->setCursor(Qt::PointingHandCursor);
        category_buttons.push_back(btn);
        nav_layout->addWidget(btn);
        connect(btn, &QPushButton::clicked, this, [this, i]() { SetCategoryIndex(i); });
    }

    nav_layout->addStretch(1);

    connect(search_input, &QLineEdit::textChanged, this, &SettingsView::RebuildPerformanceFilter);
    connect(search_input, &QLineEdit::returnPressed, this, [this] {
        for (int i = 0; i < static_cast<int>(category_buttons.size()); ++i) {
            if (!category_buttons[i]->isHidden()) {
                SetCategoryIndex(i);
                return;
            }
        }
    });
}

void SettingsView::BuildContentStack() {
    content_stack = new QStackedWidget(this);
    content_stack->setObjectName(QStringLiteral("RekkaSettingsContent"));

    performance_page = BuildPerformancePage();
    content_stack->addWidget(performance_page);

    for (int i = 1; i < 10; ++i) {
        content_stack->addWidget(new QWidget(content_stack));
    }

    content_stack->setCurrentIndex(0);
}

QWidget* SettingsView::BuildPerformancePage() {
    auto* page = new QWidget(content_stack);

    auto* scroll = new QScrollArea(page);
    scroll->setObjectName(QStringLiteral("RekkaPerfScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* container = new QWidget;
    container->setStyleSheet(QStringLiteral("background: #1c1f24;"));
    container->setMaximumWidth(kMaxContentWidth);

    auto* container_layout = new QVBoxLayout(container);
    container_layout->setContentsMargins(44, 32, 44, 36);
    container_layout->setSpacing(0);

    auto* title = new QLabel(tr("Performance"), container);
    title->setObjectName(QStringLiteral("RekkaPageTitle"));
    auto* subtitle = new QLabel(tr("Speed, smoothness and delay."), container);
    subtitle->setObjectName(QStringLiteral("RekkaPageSubtitle"));
    subtitle->setContentsMargins(0, 4, 0, 0);
    container_layout->addWidget(title);
    container_layout->addWidget(subtitle);

    auto add_section = [&](const QString& name, int top_margin) {
        auto* header = new QLabel(name, container);
        header->setObjectName(QStringLiteral("RekkaSectionHeader"));
        container_layout->addSpacing(top_margin);
        container_layout->addWidget(header);
        container_layout->addSpacing(6);
        perf_headers.push_back(header);
    };

    auto add_row = [&](const QString& row_title, const QString& desc, QWidget* control,
                       QWidget** out_divider = nullptr) -> QWidget* {
        auto* row = new QWidget(container);
        auto* row_layout = new QHBoxLayout(row);
        row_layout->setContentsMargins(0, 14, 0, 14);
        row_layout->setSpacing(16);

        auto* text_column = new QWidget(row);
        auto* text_layout = new QVBoxLayout(text_column);
        text_layout->setContentsMargins(0, 0, 0, 0);
        text_layout->setSpacing(3);

        auto* title_label = new QLabel(row_title, text_column);
        title_label->setObjectName(QStringLiteral("RekkaRowTitle"));
        auto* desc_label = new QLabel(desc, text_column);
        desc_label->setObjectName(QStringLiteral("RekkaRowDesc"));
        desc_label->setWordWrap(true);

        text_layout->addWidget(title_label);
        text_layout->addWidget(desc_label);

        row_layout->addWidget(text_column, 1);
        row_layout->addWidget(control, 0, Qt::AlignVCenter);

        container_layout->addWidget(row);

        auto* line = new QFrame(container);
        line->setFrameShape(QFrame::HLine);
        line->setFixedHeight(1);
        line->setStyleSheet(QStringLiteral("background: #282c34; border: none;"));
        container_layout->addWidget(line);

        control->setAccessibleName(row_title);
        control->setAccessibleDescription(desc);
        perf_rows.push_back(row);
        perf_dividers.push_back(line);
        perf_row_titles.push_back(row_title);
        perf_row_descs.push_back(desc);

        if (out_divider != nullptr) {
            *out_divider = line;
        }
        return row;
    };

    // ---- Profile section ----
    add_section(tr("Profile"), 22);
    profile_segmented =
        new RekkaUI::SegmentedControl({tr("Quality"), tr("Balanced"), tr("Speed")}, container);
    add_row(tr("Performance profile"), tr("How closely the graphics chip is imitated. Quality is the most exact, Speed the fastest."), profile_segmented);

    // ---- Smoothness section ----
    add_section(tr("Smoothness"), 24);
    frame_gen_switch = new RekkaUI::ToggleSwitch(container);
    add_row(tr("Frame generation"), tr("Draws extra frames between the real ones."),
            frame_gen_switch);

    frame_gen_mode_combo = new QComboBox(container);
    frame_gen_mode_combo->addItem(tr("Dynamic (Target FPS)"),
                                  static_cast<int>(Settings::RLMotionMode::TargetFps));
    frame_gen_mode_combo->addItem(tr("Match display"),
                                  static_cast<int>(Settings::RLMotionMode::MatchDisplay));
    frame_gen_mode_combo->addItem(tr("2x multiplier"),
                                  static_cast<int>(Settings::RLMotionMode::Double));
    frame_gen_mode_combo->addItem(tr("3x multiplier"),
                                  static_cast<int>(Settings::RLMotionMode::Triple));
    frame_gen_mode_combo->addItem(tr("4x multiplier"),
                                  static_cast<int>(Settings::RLMotionMode::Quadruple));
    frame_gen_mode_combo->setMinimumWidth(200);
    frame_gen_mode_row =
        add_row(tr("Frame generation mode"),
                tr("Dynamic adapts generated frames to hit your target framerate."),
                frame_gen_mode_combo, &frame_gen_mode_divider);

    target_fps_spin = new QSpinBox(container);
    target_fps_spin->setRange(30, 360);
    target_fps_spin->setSingleStep(10);
    target_fps_spin->setSuffix(tr(" FPS"));
    target_fps_spin->setMinimumWidth(140);
    target_fps_row = add_row(tr("Target framerate"),
                             tr("Desired output framerate (30-360 FPS)."), target_fps_spin,
                             &target_fps_divider);

    frame_counter_combo = new QComboBox(container);
    frame_counter_combo->addItem(tr("Off"), static_cast<int>(Settings::FrameCounterPosition::Off));
    frame_counter_combo->addItem(tr("Top left"), static_cast<int>(Settings::FrameCounterPosition::TopLeft));
    frame_counter_combo->addItem(tr("Top right"), static_cast<int>(Settings::FrameCounterPosition::TopRight));
    frame_counter_combo->addItem(tr("Bottom left"),
                 static_cast<int>(Settings::FrameCounterPosition::BottomLeft));
    frame_counter_combo->addItem(tr("Bottom right"),
                 static_cast<int>(Settings::FrameCounterPosition::BottomRight));
    frame_counter_combo->setMinimumWidth(190);
    add_row(tr("Frame counter"),
            tr("Shows real frames / frames with frame generation, such as 60/120. Needs Vulkan."),
            frame_counter_combo);

    low_latency_switch = new RekkaUI::ToggleSwitch(container);
    add_row(tr("Ultra low latency"), tr("Shortens the time from button press to picture."),
            low_latency_switch);

    low_latency_warning =
        new QLabel(tr("Frame generation pauses while Ultra low latency is on."), container);
    low_latency_warning->setObjectName(QStringLiteral("RekkaWarning"));
    low_latency_warning->hide();
    container_layout->addWidget(low_latency_warning);

    frame_pacing_combo = new QComboBox(container);
    frame_pacing_combo->addItem(tr("Auto"),
                                static_cast<int>(Settings::FramePacingMode::Target_Auto));
    frame_pacing_combo->addItem(tr("30 FPS"),
                                static_cast<int>(Settings::FramePacingMode::Target_30));
    frame_pacing_combo->addItem(tr("60 FPS"),
                                static_cast<int>(Settings::FramePacingMode::Target_60));
    frame_pacing_combo->addItem(tr("90 FPS"),
                                static_cast<int>(Settings::FramePacingMode::Target_90));
    frame_pacing_combo->addItem(tr("120 FPS"),
                                static_cast<int>(Settings::FramePacingMode::Target_120));
    frame_pacing_combo->setMinimumWidth(190);
    add_row(tr("Frame pacing"), tr("Evens out the time between frames."), frame_pacing_combo);

    vsync_combo = new QComboBox(container);
    vsync_combo->addItem(tr("Off (Immediate)"), static_cast<int>(Settings::VSyncMode::Immediate));
    vsync_combo->addItem(tr("Mailbox"), static_cast<int>(Settings::VSyncMode::Mailbox));
    vsync_combo->addItem(tr("On (FIFO)"), static_cast<int>(Settings::VSyncMode::Fifo));
    vsync_combo->addItem(tr("FIFO Relaxed"), static_cast<int>(Settings::VSyncMode::FifoRelaxed));
    vsync_combo->setMinimumWidth(190);
    add_row(tr("VSync"), tr("Stops tearing."), vsync_combo);

    // ---- Speed section ----
    add_section(tr("Speed"), 24);
    multicore_switch = new RekkaUI::ToggleSwitch(container);
    add_row(tr("Multi-core renderer"), tr("Experimental. Spreads drawing over more CPU cores."),
            multicore_switch);

    speed_limit_combo = new QComboBox(container);
    speed_limit_combo->addItem(tr("100%"), 100);
    speed_limit_combo->addItem(tr("120%"), 120);
    speed_limit_combo->addItem(tr("150%"), 150);
    speed_limit_combo->addItem(tr("200%"), 200);
    speed_limit_combo->addItem(tr("Unlimited"), -1);
    speed_limit_combo->setMinimumWidth(190);
    add_row(tr("Speed limit"), tr("100% is the speed of a real Switch."), speed_limit_combo);

    container_layout->addStretch(1);

    scroll->setWidget(container);

    auto* page_layout = new QVBoxLayout(page);
    page_layout->setContentsMargins(0, 0, 0, 0);
    page_layout->setSpacing(0);
    page_layout->addWidget(scroll);

    connect(profile_segmented, &RekkaUI::SegmentedControl::currentIndexChanged, this,
            &SettingsView::OnPerformanceChanged);
    connect(frame_gen_switch, &RekkaUI::ToggleSwitch::toggled, this,
            &SettingsView::OnFrameGenerationToggled);
    connect(frame_gen_mode_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &SettingsView::OnFrameGenerationModeChanged);
    connect(target_fps_spin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            &SettingsView::OnTargetFpsChanged);
    connect(frame_counter_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &SettingsView::OnPerformanceChanged);
    connect(low_latency_switch, &RekkaUI::ToggleSwitch::toggled, this,
            &SettingsView::OnPerformanceChanged);
    connect(frame_pacing_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &SettingsView::OnPerformanceChanged);
    connect(vsync_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &SettingsView::OnPerformanceChanged);
    connect(multicore_switch, &RekkaUI::ToggleSwitch::toggled, this,
            &SettingsView::OnPerformanceChanged);
    connect(speed_limit_combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &SettingsView::OnPerformanceChanged);

    return page;
}

void SettingsView::OnFrameGenerationToggled(bool checked) {
    if (syncing) {
        return;
    }
    if (checked) {
        const auto mode = static_cast<Settings::RLMotionMode>(
            frame_gen_mode_combo->currentData().toInt());
        Settings::values.rl_motion.SetValue(mode == Settings::RLMotionMode::Off
                                                ? Settings::RLMotionMode::TargetFps
                                                : mode);
    } else {
        Settings::values.rl_motion.SetValue(Settings::RLMotionMode::Off);
    }
    RefreshPerformanceVisibility();
    OnPerformanceChanged();
}

void SettingsView::OnFrameGenerationModeChanged(int index) {
    if (syncing || index < 0) {
        return;
    }
    Settings::values.rl_motion.SetValue(
        static_cast<Settings::RLMotionMode>(frame_gen_mode_combo->itemData(index).toInt()));
    {
        QSignalBlocker blocker(frame_gen_switch);
        frame_gen_switch->setChecked(true);
    }
    RefreshPerformanceVisibility();
    OnPerformanceChanged();
}

void SettingsView::OnTargetFpsChanged(int value) {
    if (syncing) {
        return;
    }
    Settings::values.rl_motion_target_fps.SetValue(static_cast<u32>(value));
    OnPerformanceChanged();
}

void SettingsView::RefreshPerformanceVisibility() {
    const bool frame_gen_on = frame_gen_switch->isChecked();
    if (frame_gen_mode_row != nullptr) {
        frame_gen_mode_row->setVisible(frame_gen_on);
    }
    if (frame_gen_mode_divider != nullptr) {
        frame_gen_mode_divider->setVisible(frame_gen_on);
    }

    const bool target_fps_visible =
        frame_gen_on &&
        frame_gen_mode_combo->currentData().toInt() ==
            static_cast<int>(Settings::RLMotionMode::TargetFps);
    if (target_fps_row != nullptr) {
        target_fps_row->setVisible(target_fps_visible);
    }
    if (target_fps_divider != nullptr) {
        target_fps_divider->setVisible(target_fps_visible);
    }

    low_latency_warning->setVisible(frame_gen_on && low_latency_switch->isChecked());
}

bool SettingsView::IsRuntimeLocked() const {
    return system.IsPoweredOn();
}

void SettingsView::SyncFromSettings() {
    syncing = true;

    {
        QSignalBlocker blocker_profile(profile_segmented);
        const auto gpu_acc = Settings::values.gpu_accuracy.GetValue();
        int profile_index = 1;
        if (gpu_acc == Settings::GpuAccuracy::High) {
            profile_index = 0;
        } else if (gpu_acc == Settings::GpuAccuracy::Low) {
            profile_index = 2;
        }
        profile_segmented->setCurrentIndex(profile_index);
    }

    {
        QSignalBlocker blocker_fg(frame_gen_switch);
        frame_gen_switch->setChecked(Settings::values.rl_motion.GetValue() !=
                                     Settings::RLMotionMode::Off);
    }

    {
        QSignalBlocker blocker_mode(frame_gen_mode_combo);
        const auto motion_mode = Settings::values.rl_motion.GetValue();
        const int target_data = static_cast<int>(
            motion_mode == Settings::RLMotionMode::Off ? Settings::RLMotionMode::TargetFps
                                                       : motion_mode);
        for (int i = 0; i < frame_gen_mode_combo->count(); ++i) {
            if (frame_gen_mode_combo->itemData(i).toInt() == target_data) {
                frame_gen_mode_combo->setCurrentIndex(i);
                break;
            }
        }
    }

    {
        QSignalBlocker blocker_fps(target_fps_spin);
        target_fps_spin->setValue(
            static_cast<int>(Settings::values.rl_motion_target_fps.GetValue()));
    }

    {
        QSignalBlocker blocker_counter(frame_counter_combo);
        frame_counter_combo->setCurrentIndex(frame_counter_combo->findData(
            static_cast<int>(Settings::values.frame_counter.GetValue())));
    }

    {
        QSignalBlocker blocker_ll(low_latency_switch);
        low_latency_switch->setChecked(Settings::values.rl_low_latency.GetValue());
    }

    {
        QSignalBlocker blocker_pacing(frame_pacing_combo);
        const int pacing = static_cast<int>(Settings::values.frame_pacing_mode.GetValue());
        for (int i = 0; i < frame_pacing_combo->count(); ++i) {
            if (frame_pacing_combo->itemData(i).toInt() == pacing) {
                frame_pacing_combo->setCurrentIndex(i);
                break;
            }
        }
    }

    {
        QSignalBlocker blocker_vsync(vsync_combo);
        const int vsync = static_cast<int>(Settings::values.vsync_mode.GetValue());
        for (int i = 0; i < vsync_combo->count(); ++i) {
            if (vsync_combo->itemData(i).toInt() == vsync) {
                vsync_combo->setCurrentIndex(i);
                break;
            }
        }
    }

    {
        QSignalBlocker blocker_mc(multicore_switch);
        multicore_switch->setChecked(Settings::values.rl_multicore.GetValue());
    }

    {
        QSignalBlocker blocker_speed(speed_limit_combo);
        const int limit = Settings::values.use_speed_limit.GetValue()
                              ? static_cast<int>(Settings::values.speed_limit.GetValue())
                              : -1;
        int index = speed_limit_combo->findData(limit);
        if (index < 0) {
            // Any other percentage can be set on the General page and with hotkeys.
            index = speed_limit_combo->count();
            speed_limit_combo->addItem(tr("%1%").arg(limit), limit);
        }
        speed_limit_combo->setCurrentIndex(index);
    }

    const bool locked = IsRuntimeLocked();
    profile_segmented->setEnabled(!locked || Settings::values.gpu_accuracy.RuntimeModifiable());
    frame_gen_switch->setEnabled(!locked || Settings::values.rl_motion.RuntimeModifiable());
    frame_gen_mode_combo->setEnabled(!locked || Settings::values.rl_motion.RuntimeModifiable());
    target_fps_spin->setEnabled(!locked || Settings::values.rl_motion_target_fps.RuntimeModifiable());
    low_latency_switch->setEnabled(!locked || Settings::values.rl_low_latency.RuntimeModifiable());
    frame_pacing_combo->setEnabled(!locked || Settings::values.frame_pacing_mode.RuntimeModifiable());
    vsync_combo->setEnabled(!locked || Settings::values.vsync_mode.RuntimeModifiable());
    multicore_switch->setEnabled(!locked || Settings::values.rl_multicore.RuntimeModifiable());
    speed_limit_combo->setEnabled(!locked || Settings::values.speed_limit.RuntimeModifiable());

    RefreshPerformanceVisibility();

    previous_theme = UISettings::values.theme;

    syncing = false;
}

void SettingsView::ApplyPerformanceToSettings() {
    if (profile_segmented->isEnabled()) {
        switch (profile_segmented->currentIndex()) {
        case 0:
            Settings::values.gpu_accuracy.SetValue(Settings::GpuAccuracy::High);
            break;
        case 2:
            Settings::values.gpu_accuracy.SetValue(Settings::GpuAccuracy::Low);
            break;
        case 1:
        default:
            Settings::values.gpu_accuracy.SetValue(Settings::GpuAccuracy::Medium);
            break;
        }
    }

    if (frame_gen_switch->isEnabled()) {
        if (frame_gen_switch->isChecked()) {
            const auto mode = static_cast<Settings::RLMotionMode>(
                frame_gen_mode_combo->currentData().toInt());
            Settings::values.rl_motion.SetValue(mode == Settings::RLMotionMode::Off
                                                    ? Settings::RLMotionMode::TargetFps
                                                    : mode);
        } else {
            Settings::values.rl_motion.SetValue(Settings::RLMotionMode::Off);
        }
    }

    if (target_fps_spin->isEnabled()) {
        Settings::values.rl_motion_target_fps.SetValue(static_cast<u32>(target_fps_spin->value()));
    }

    Settings::values.frame_counter.SetValue(
        static_cast<Settings::FrameCounterPosition>(frame_counter_combo->currentData().toInt()));

    if (low_latency_switch->isEnabled()) {
        Settings::values.rl_low_latency.SetValue(low_latency_switch->isChecked());
    }
    if (frame_pacing_combo->isEnabled()) {
        Settings::values.frame_pacing_mode.SetValue(
            static_cast<Settings::FramePacingMode>(frame_pacing_combo->currentData().toInt()));
    }
    if (vsync_combo->isEnabled()) {
        Settings::values.vsync_mode.SetValue(
            static_cast<Settings::VSyncMode>(vsync_combo->currentData().toInt()));
    }
    if (multicore_switch->isEnabled()) {
        Settings::values.rl_multicore.SetValue(multicore_switch->isChecked());
    }

    if (speed_limit_combo->isEnabled()) {
        const int speed_val = speed_limit_combo->currentData().toInt();
        if (speed_val < 0) {
            Settings::values.use_speed_limit.SetValue(false);
        } else {
            Settings::values.use_speed_limit.SetValue(true);
            Settings::values.speed_limit.SetValue(static_cast<u16>(speed_val));
        }
    }
}

void SettingsView::OnPerformanceChanged() {
    if (syncing) {
        return;
    }

    ApplyPerformanceToSettings();
    RefreshPerformanceVisibility();
    system.ApplySettings();
    emit SettingsApplied();
}

void SettingsView::RebuildPerformanceFilter() {
    const QString text = search_input->text().trimmed();
    const bool filtering = !text.isEmpty();

    bool any_row = false;
    for (size_t i = 0; i < perf_rows.size(); ++i) {
        const bool match = !filtering ||
                           perf_row_titles[i].contains(text, Qt::CaseInsensitive) ||
                           perf_row_descs[i].contains(text, Qt::CaseInsensitive);
        perf_rows[i]->setVisible(match);
        perf_dividers[i]->setVisible(match);
        any_row |= match;
    }
    for (QWidget* header : perf_headers) {
        header->setVisible(!filtering);
    }

    if (!filtering) {
        RefreshPerformanceVisibility();
    }

    // What the other pages are about, so that a search for a setting leads to its page.
    const std::array<QString, 10> keywords{
        QString{},
        tr("renderer Vulkan OpenGL resolution scale filter FSR sharpness anti-aliasing aspect "
           "ratio fullscreen shaders ASTC GPU device background color video"),
        tr("audio volume mute output input device microphone engine"),
        tr("gamepad joycon pro controller keyboard mouse touch vibration motion gyro player "
           "input mapping profile"),
        tr("region language time zone clock date docked handheld CPU accuracy backend memory "
           "layout user profiles avatar applets device name serial"),
        tr("folders directories NAND SD card saves dump mods updates DLC cache screenshots"),
        tr("theme language covers icons list confirm exit pause background window title "
           "Discord updates reset multicore speed limit turbo slow"),
        tr("keyboard shortcuts buttons"),
        tr("GPU accuracy async shaders pipeline cache frame pacing latency frame generation "
           "RedLine ASTC anisotropic compute extensions dynamic state"),
        tr("log logging debug network proxy web token API telemetry crash dump"),
    };
    for (size_t i = 0; i < category_buttons.size(); ++i) {
        const bool match = !filtering ||
                           category_buttons[i]->text().contains(text, Qt::CaseInsensitive) ||
                           keywords[i].contains(text, Qt::CaseInsensitive) || (i == 0 && any_row);
        category_buttons[i]->setVisible(match);
    }
}

void SettingsView::SetCategoryIndex(int index) {
    if (index < 0 || index >= 10) {
        return;
    }
    if (index != current_category) {
        CommitOpenPage();
        SyncFromSettings();
    }
    current_category = index;
    EnsureLegacyPageBuilt(index);
    content_stack->setCurrentIndex(index);
    UpdateNavButton(index);
}

void SettingsView::UpdateNavButton(int index) {
    for (int i = 0; i < static_cast<int>(category_buttons.size()); ++i) {
        QSignalBlocker blocker(category_buttons[i]);
        category_buttons[i]->setChecked(i == index);
    }
}

void SettingsView::EnsureLegacyPageBuilt(int index) {
    if (legacy_built[index]) {
        return;
    }
    legacy_built[index] = true;
    Settings::SetConfiguringGlobal(true);

    auto* page = new QWidget(content_stack);
    page->setObjectName(QStringLiteral("RekkaSettingsPage"));
    auto* page_layout = new QVBoxLayout(page);
    page_layout->setContentsMargins(32, 24, 32, 20);
    page_layout->setSpacing(14);

    QString title_text;
    QString subtitle_text;

    auto add_header = [&](QWidget* content_widget) -> QPushButton* {
        auto* header = new QWidget(page);
        auto* header_layout = new QHBoxLayout(header);
        header_layout->setContentsMargins(0, 0, 0, 4);
        header_layout->setSpacing(12);

        auto* title_box = new QWidget(header);
        auto* title_layout = new QVBoxLayout(title_box);
        title_layout->setContentsMargins(0, 0, 0, 0);
        title_layout->setSpacing(2);

        auto* title_label = new QLabel(title_text, title_box);
        title_label->setObjectName(QStringLiteral("RekkaPageTitle"));
        auto* subtitle_label = new QLabel(subtitle_text, title_box);
        subtitle_label->setObjectName(QStringLiteral("RekkaPageSubtitle"));
        title_layout->addWidget(title_label);
        title_layout->addWidget(subtitle_label);

        header_layout->addWidget(title_box, 1);

        auto* save_button = new QPushButton(tr("Save changes"), header);
        save_button->setObjectName(QStringLiteral("RekkaSaveButton"));
        save_button->setCursor(Qt::PointingHandCursor);
        header_layout->addWidget(save_button, 0, Qt::AlignVCenter);

        page_layout->addWidget(header);
        // Some pages need more room than a small window has. Without this they would enlarge it.
        auto* scroll = new QScrollArea(page);
        scroll->setObjectName(QStringLiteral("RekkaPerfScroll"));
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(content_widget);
        page_layout->addWidget(scroll, 1);

        return save_button;
    };

    switch (index) {
    case 1: {
        title_text = tr("Picture");
        subtitle_text = tr("Resolution, renderer, scaling and display.");
        graphics_tab = new ConfigureGraphics(
            system, vk_device_records,
            [this]() {
                if (graphics_advanced_tab != nullptr) {
                    graphics_advanced_tab->ExposeComputeOption();
                }
            },
            [this](Settings::AspectRatio ratio, Settings::ResolutionSetup setup) {
                if (ui_tab != nullptr) {
                    ui_tab->UpdateScreenshotInfo(ratio, setup);
                }
            },
            nullptr, *builder, page);
        graphics_tab->SetConfiguration();
        QPushButton* save = add_header(graphics_tab);
        connect(save, &QPushButton::clicked, this, [this]() {
            graphics_tab->ApplyConfiguration();
            system.ApplySettings();
            emit SettingsApplied();
        });
        break;
    }
    case 2: {
        title_text = tr("Sound");
        subtitle_text = tr("Audio output engine, device and volume.");
        audio_tab = new ConfigureAudio(system, nullptr, *builder, page);
        audio_tab->SetConfiguration();
        QPushButton* save = add_header(audio_tab);
        connect(save, &QPushButton::clicked, this, [this]() {
            audio_tab->ApplyConfiguration();
            system.ApplySettings();
            emit SettingsApplied();
        });
        break;
    }
    case 3: {
        title_text = tr("Controllers");
        subtitle_text = tr("Gamepads, motion controls and player mapping.");
        input_tab = new ConfigureInput(system, page);
        input_tab->Initialize(input_subsystem);
        QPushButton* save = add_header(input_tab);
        connect(save, &QPushButton::clicked, this, [this]() {
            input_tab->ApplyConfiguration();
            system.ApplySettings();
            emit SettingsApplied();
        });
        break;
    }
    case 4: {
        title_text = tr("Console");
        subtitle_text = tr("System region, CPU, user profiles and applets.");
        console_tabs = new QTabWidget(page);
        system_tab = new ConfigureSystem(system, nullptr, *builder, console_tabs);
        cpu_tab = new ConfigureCpu(system, nullptr, *builder, console_tabs);
        profile_tab = new ConfigureProfileManager(system, console_tabs);
        applets_tab = new ConfigureApplets(system, nullptr, *builder, console_tabs);
        system_tab->SetConfiguration();
        cpu_tab->SetConfiguration();
        applets_tab->SetConfiguration();
        console_tabs->addTab(system_tab, tr("System"));
        console_tabs->addTab(cpu_tab, tr("CPU"));
        console_tabs->addTab(profile_tab, tr("Profiles"));
        console_tabs->addTab(applets_tab, tr("Applets"));
        QPushButton* save = add_header(console_tabs);
        connect(save, &QPushButton::clicked, this, [this]() {
            system_tab->ApplyConfiguration();
            cpu_tab->ApplyConfiguration();
            profile_tab->ApplyConfiguration();
            applets_tab->ApplyConfiguration();
            system.ApplySettings();
            emit SettingsApplied();
        });
        break;
    }
    case 5: {
        title_text = tr("Games and files");
        subtitle_text = tr("Directories, NAND, SD card and game paths.");
        filesystem_tab = new ConfigureFilesystem(page);
        QPushButton* save = add_header(filesystem_tab);
        connect(save, &QPushButton::clicked, this, [this]() {
            filesystem_tab->ApplyConfiguration();
            system.ApplySettings();
            emit ExternalContentDirsChanged();
            emit SettingsApplied();
        });
        break;
    }
    case 6: {
        title_text = tr("Rekka app");
        subtitle_text = tr("Theme, language, library view and startup behavior.");
        rekka_app_tabs = new QTabWidget(page);
        general_tab = new ConfigureGeneral(system, nullptr, *builder, rekka_app_tabs);
        ui_tab = new ConfigureUi(system, rekka_app_tabs);
        general_tab->SetConfiguration();
        rekka_app_tabs->addTab(general_tab, tr("General"));
        rekka_app_tabs->addTab(ui_tab, tr("UI && Game List"));
        connect(ui_tab, &ConfigureUi::LanguageChanged, this, &SettingsView::LanguageChanged);
        connect(general_tab, &ConfigureGeneral::ExternalContentDirsChanged, this,
                &SettingsView::ExternalContentDirsChanged);
        QPushButton* save = add_header(rekka_app_tabs);
        connect(save, &QPushButton::clicked, this, [this]() {
            general_tab->ApplyConfiguration();
            ui_tab->ApplyConfiguration();
            system.ApplySettings();
            const std::string& theme = UISettings::values.theme;
            if (theme != previous_theme) {
                previous_theme = theme;
                emit ThemeChanged();
            }
            emit SettingsApplied();
        });
        break;
    }
    case 7: {
        title_text = tr("Hotkeys");
        subtitle_text = tr("Keyboard shortcuts for playback and window controls.");
        hotkeys_tab = new ConfigureHotkeys(system.HIDCore(), page);
        hotkeys_tab->Populate(registry);
        QPushButton* save = add_header(hotkeys_tab);
        connect(save, &QPushButton::clicked, this, [this]() {
            hotkeys_tab->ApplyConfiguration(registry);
            system.ApplySettings();
            emit SettingsApplied();
        });
        break;
    }
    case 8: {
        title_text = tr("Game fixes");
        subtitle_text = tr("Advanced graphics options, performance tuning and extensions.");
        game_fixes_tabs = new QTabWidget(page);
        graphics_advanced_tab =
            new ConfigureGraphicsAdvanced(system, nullptr, *builder, game_fixes_tabs);
        graphics_extensions_tab =
            new ConfigureGraphicsExtensions(system, nullptr, *builder, game_fixes_tabs);
        graphics_advanced_tab->SetConfiguration();
        graphics_extensions_tab->SetConfiguration();
        game_fixes_tabs->addTab(graphics_advanced_tab, tr("Graphics Advanced"));
        game_fixes_tabs->addTab(graphics_advanced_tab->RedLinePage(), tr("Rekka Graphics"));
        game_fixes_tabs->addTab(graphics_extensions_tab, tr("Graphics Extensions"));
        QPushButton* save = add_header(game_fixes_tabs);
        connect(save, &QPushButton::clicked, this, [this]() {
            graphics_advanced_tab->ApplyConfiguration();
            graphics_extensions_tab->ApplyConfiguration();
            system.ApplySettings();
            SyncFromSettings();
            emit SettingsApplied();
        });
        break;
    }
    case 9: {
        title_text = tr("Developer");
        subtitle_text = tr("Logging, debugging, network and web services.");
        developer_tabs = new QTabWidget(page);
        debug_tab_tab = new ConfigureDebugTab(system, developer_tabs);
        network_tab = new ConfigureNetwork(system, developer_tabs);
        web_tab = new ConfigureWeb(developer_tabs);
        debug_tab_tab->SetCurrentIndex(0);
        developer_tabs->addTab(debug_tab_tab, tr("Debug"));
        developer_tabs->addTab(network_tab, tr("Network"));
        developer_tabs->addTab(web_tab, tr("Web"));
        QPushButton* save = add_header(developer_tabs);
        connect(save, &QPushButton::clicked, this, [this]() {
            debug_tab_tab->ApplyConfiguration();
            network_tab->ApplyConfiguration();
            web_tab->ApplyConfiguration();
            system.ApplySettings();
            emit SettingsApplied();
        });
        break;
    }
    default:
        break;
    }

    if (QWidget* placeholder = content_stack->widget(index); placeholder != nullptr) {
        content_stack->removeWidget(placeholder);
        placeholder->deleteLater();
    }
    content_stack->insertWidget(index, page);
}

void SettingsView::ApplyLegacyTabs() {
    if (graphics_tab != nullptr) graphics_tab->ApplyConfiguration();
    if (audio_tab != nullptr) audio_tab->ApplyConfiguration();
    if (input_tab != nullptr) input_tab->ApplyConfiguration();
    if (system_tab != nullptr) system_tab->ApplyConfiguration();
    if (cpu_tab != nullptr) cpu_tab->ApplyConfiguration();
    if (profile_tab != nullptr) profile_tab->ApplyConfiguration();
    if (applets_tab != nullptr) applets_tab->ApplyConfiguration();
    if (filesystem_tab != nullptr) filesystem_tab->ApplyConfiguration();
    if (general_tab != nullptr) general_tab->ApplyConfiguration();
    if (ui_tab != nullptr) ui_tab->ApplyConfiguration();
    if (hotkeys_tab != nullptr) hotkeys_tab->ApplyConfiguration(registry);
    if (graphics_advanced_tab != nullptr) graphics_advanced_tab->ApplyConfiguration();
    if (graphics_extensions_tab != nullptr) graphics_extensions_tab->ApplyConfiguration();
    if (debug_tab_tab != nullptr) debug_tab_tab->ApplyConfiguration();
    if (network_tab != nullptr) network_tab->ApplyConfiguration();
    if (web_tab != nullptr) web_tab->ApplyConfiguration();
}

void SettingsView::CommitOpenPage() {
    // The performance page saves every change at once.
    if (current_category == 0 || !legacy_built[current_category]) {
        return;
    }
    ApplyLegacyTabs();
    system.ApplySettings();

    graphics_tab = nullptr;
    audio_tab = nullptr;
    input_tab = nullptr;
    console_tabs = nullptr;
    system_tab = nullptr;
    cpu_tab = nullptr;
    profile_tab = nullptr;
    applets_tab = nullptr;
    filesystem_tab = nullptr;
    rekka_app_tabs = nullptr;
    general_tab = nullptr;
    ui_tab = nullptr;
    hotkeys_tab = nullptr;
    game_fixes_tabs = nullptr;
    graphics_advanced_tab = nullptr;
    graphics_extensions_tab = nullptr;
    developer_tabs = nullptr;
    debug_tab_tab = nullptr;
    network_tab = nullptr;
    web_tab = nullptr;

    QWidget* page = content_stack->widget(current_category);
    content_stack->insertWidget(current_category, new QWidget(content_stack));
    content_stack->removeWidget(page);
    page->deleteLater();
    legacy_built[current_category] = false;

    const std::string& theme = UISettings::values.theme;
    if (theme != previous_theme) {
        previous_theme = theme;
        emit ThemeChanged();
    }
    emit SettingsApplied();
}

void SettingsView::ApplyAllChanges() {
    CommitOpenPage();
}

} // namespace RekkaUI
