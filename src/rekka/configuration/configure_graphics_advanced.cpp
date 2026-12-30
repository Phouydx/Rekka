// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <vector>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QGroupBox>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <qnamespace.h>
#include "common/settings.h"
#include "core/core.h"
#include "qt_common/config/shared_translation.h"
#include "ui_configure_graphics_advanced.h"
#include "rekka/configuration/configuration_shared.h"
#include "rekka/configuration/configure_graphics_advanced.h"
#include "rekka/configuration/redline_preset.h"
#include "rekka/configuration/shared_widget.h"

namespace {

using RedLineWidget = ConfigurationShared::Widget;

QAction* FindRLMonitorAction() {
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        auto* window = qobject_cast<QMainWindow*>(widget);
        if (window == nullptr) {
            continue;
        }
        if (auto* action = window->findChild<QAction*>(QStringLiteral("actionRLMonitor"))) {
            return action;
        }
    }
    return nullptr;
}

void ShowSelection(RedLineWidget* widget, int index, bool local) {
    const QSignalBlocker blocker{widget->combobox};
    widget->combobox->setCurrentIndex(index);
    if (auto* button = widget->restore_button) {
        button->setEnabled(local);
        button->setVisible(local);
    }
}

/// Says under the low latency row when one of the selected options has no effect.
void ConnectConflictNote(RedLineWidget* low_latency, const std::map<u32, RedLineWidget*>& widgets,
                         QWidget* parent, QVBoxLayout* layout) {
    const auto motion = widgets.find(Settings::values.rl_motion.Id());
    if (!low_latency->checkbox || motion == widgets.end() || !motion->second->combobox) {
        return;
    }
    auto* note = new QLabel(parent);
    note->setWordWrap(true);
    layout->addWidget(note);
    const auto update = [note, latency = low_latency->checkbox, combo = motion->second->combobox] {
        QString text;
        if (latency->isChecked() && !Settings::values.use_multi_core.GetValue()) {
            text = ConfigureGraphicsAdvanced::tr(
                "Ultra low latency has no effect while Multicore CPU Emulation is off.");
        } else if (latency->isChecked() &&
                   combo->currentIndex() != static_cast<int>(Settings::RLMotionMode::Off)) {
            text = ConfigureGraphicsAdvanced::tr(
                "RL-Motion stays off while Ultra low latency is on.");
        }
        note->setText(text);
        note->setVisible(!text.isEmpty());
    };
    QObject::connect(low_latency->checkbox, &QCheckBox::toggled, note, update);
    QObject::connect(motion->second->combobox, &QComboBox::currentIndexChanged, note, update);
    update();
}

/// Shows the target frame rate row only while Dynamic (Target FPS) mode is selected.
void ConnectTargetFps(const std::map<u32, RedLineWidget*>& widgets, QObject* context) {
    const auto motion = widgets.find(Settings::values.rl_motion.Id());
    const auto target = widgets.find(Settings::values.rl_motion_target_fps.Id());
    if (motion == widgets.end() || target == widgets.end() || !motion->second->combobox ||
        !target->second->spinbox) {
        return;
    }
    auto* row = target->second;
    const bool can_enable = row->isEnabled();
    const auto update = [row, can_enable, combo = motion->second->combobox] {
        const bool active =
            combo->currentIndex() == static_cast<int>(Settings::RLMotionMode::TargetFps);
        row->setVisible(active);
        row->setEnabled(active && can_enable);
    };
    QObject::connect(motion->second->combobox, &QComboBox::currentIndexChanged, context, update);
    update();
}

void ConnectRedLine(const std::map<u32, RedLineWidget*>& widgets, QObject* context) {
    using namespace RedLinePreset;
    const auto& settings = Settings::values;
    auto* profile = widgets.at(settings.rl_profile.Id());
    const std::array features{
        widgets.at(settings.rl_reserve.Id()), widgets.at(settings.rl_flow.Id()),
        widgets.at(settings.rl_pace.Id()), widgets.at(settings.rl_response.Id()),
        widgets.at(settings.rl_forge.Id()),
    };
    const auto is_local = [](RedLineWidget* widget) {
        return widget->restore_button && widget->restore_button->isEnabled();
    };
    Rows rows{};
    std::transform(features.begin(), features.end(), rows.begin(),
                   [](RedLineWidget* widget) { return FromIndex(widget->combobox->currentIndex()); });
    State initial{static_cast<Profile>(profile->combobox->currentIndex()), rows};
    initial.profile_local = is_local(profile);
    for (size_t i = 0; i < features.size(); ++i) {
        initial.local[i] = is_local(features[i]);
    }
    auto state = std::make_shared<State>(initial);
    const auto show = [state, profile, features] {
        ShowSelection(profile, static_cast<int>(state->profile), state->profile_local);
        for (size_t i = 0; i < features.size(); ++i) {
            ShowSelection(features[i], ToIndex(state->rows[i]), state->local[i]);
        }
    };
    state->Initialize();
    show();

    // activated also fires when the user reselects Auto.
    QObject::connect(profile->combobox, &QComboBox::activated, context, [state, show](int index) {
        state->Select(static_cast<Profile>(index));
        show();
    });
    if (auto* reset = profile->restore_button) {
        QObject::connect(reset, &QPushButton::clicked, context, [state, show] {
            const auto& global = Settings::values;
            *state = State{global.rl_profile.GetValue(true),
                           {static_cast<int>(global.rl_reserve.GetValue(true)),
                            static_cast<int>(global.rl_flow.GetValue(true)),
                            static_cast<int>(global.rl_pace.GetValue(true)),
                            static_cast<int>(global.rl_response.GetValue(true)),
                            static_cast<int>(global.rl_forge.GetValue(true))}};
            state->Initialize();
            show();
        });
    }
    for (size_t i = 0; i < features.size(); ++i) {
        auto* combo = features[i]->combobox;
        QObject::connect(combo, &QComboBox::currentIndexChanged, context,
                         [state, show, i](int index) {
                             if (index < 0) {
                                 return;
                             }
                             state->Edit(i, FromIndex(index));
                             show();
                         });
        if (auto* reset = features[i]->restore_button) {
            // Shared widgets touch even an unchanged activation. Keep inherited rows inherited.
            QObject::connect(combo, &QComboBox::activated, context, show);
            QObject::connect(reset, &QPushButton::clicked, context, [state, show, i, combo] {
                state->Edit(i, FromIndex(combo->currentIndex()), true);
                show();
            });
        }
    }
}

} // namespace

ConfigureGraphicsAdvanced::ConfigureGraphicsAdvanced(
    const Core::System& system_, std::shared_ptr<std::vector<ConfigurationShared::Tab*>> group_,
    const ConfigurationShared::Builder& builder, QWidget* parent)
    : Tab(group_, parent), ui{std::make_unique<Ui::ConfigureGraphicsAdvanced>()}, system{system_} {

    ui->setupUi(this);

    Setup(builder);

    SetConfiguration();

    checkbox_enable_compute_pipelines->setVisible(false);
}

ConfigureGraphicsAdvanced::~ConfigureGraphicsAdvanced() = default;

void ConfigureGraphicsAdvanced::SetConfiguration() {}

void ConfigureGraphicsAdvanced::Setup(const ConfigurationShared::Builder& builder) {
    auto& normal_layout = *ui->normal_target->layout();

    redline_page = new QWidget(this);
    redline_page->setAccessibleName(tr("Rekka Graphics"));
    auto* page_layout = new QVBoxLayout(redline_page);

    // A map will sort the data for us
    std::map<u32, QWidget*> normal_hold{};
    std::map<u32, ConfigurationShared::Widget*> redline_hold{};
    ConfigurationShared::Widget* low_latency = nullptr;
    const std::vector<u32> redline_ids{
        Settings::values.rl_profile.Id(),   Settings::values.rl_reserve.Id(),
        Settings::values.rl_flow.Id(),      Settings::values.rl_pace.Id(),
        Settings::values.rl_response.Id(),  Settings::values.rl_forge.Id(),
        Settings::values.rl_motion.Id(),    Settings::values.rl_motion_target_fps.Id(),
    };

    for (auto setting :
         Settings::values.linkage.by_category[Settings::Category::RendererAdvanced]) {
        const auto request = setting->Id() == Settings::values.rl_motion_target_fps.Id()
                                 ? ConfigurationShared::RequestType::SpinBox
                                 : ConfigurationShared::RequestType::Default;
        ConfigurationShared::Widget* widget = builder.BuildWidget(setting, apply_funcs, request);

        if (widget == nullptr) {
            continue;
        }
        if (!widget->Valid()) {
            widget->deleteLater();
            continue;
        }

        const auto id = setting->Id();

        if (id == Settings::values.rl_low_latency.Id()) {
            // Not part of the profile presets, so it must stay out of redline_hold.
            low_latency = widget;
        } else if (std::find(redline_ids.begin(), redline_ids.end(), id) != redline_ids.end()) {
            redline_hold.emplace(id, widget);
        } else {
            normal_hold.emplace(id, widget);
        }

        // Keep track of enable_compute_pipelines so we can display it when needed
        if (setting->Id() == Settings::values.enable_compute_pipelines.Id()) {
            checkbox_enable_compute_pipelines = widget;
        }
    }

    if (!redline_hold.empty()) {
        auto* redline_group = new QGroupBox(tr("Performance"), redline_page);
        auto* redline_layout = new QVBoxLayout(redline_group);
        auto* warning = new QLabel(
            tr("These features are in beta and are extremely experimental."), redline_group);
        warning->setWordWrap(true);
        redline_layout->addWidget(warning);
        for (const auto& [id, widget] : redline_hold) {
            widget->setToolTipDuration(15000);
            if (widget->combobox) {
                widget->combobox->setToolTip(widget->toolTip());
                widget->combobox->setToolTipDuration(15000);
            }
            redline_layout->addWidget(widget);
        }
        if (low_latency) {
            low_latency->setToolTipDuration(15000);
            redline_layout->addWidget(low_latency);
            ConnectConflictNote(low_latency, redline_hold, redline_group, redline_layout);
        }
        ConnectTargetFps(redline_hold, redline_group);
        if (redline_hold.size() == redline_ids.size()) {
            ConnectRedLine(redline_hold, redline_group);
        }
        if (auto* monitor_action = FindRLMonitorAction()) {
            auto* open_monitor = new QPushButton(tr("Open Performance Monitor"), redline_group);
            redline_layout->addWidget(open_monitor);
            QObject::connect(open_monitor, &QPushButton::clicked, redline_group,
                             [monitor_action] { monitor_action->trigger(); });
        }
        page_layout->addWidget(redline_group);
        page_layout->addStretch();
    }

    for (const auto& [id, widget] : normal_hold) {
        normal_layout.addWidget(widget);
    }
}

void ConfigureGraphicsAdvanced::ApplyConfiguration() {
    const bool is_powered_on = system.IsPoweredOn();
    for (const auto& func : apply_funcs) {
        func(is_powered_on);
    }
}

void ConfigureGraphicsAdvanced::changeEvent(QEvent* event) {
    if (event->type() == QEvent::LanguageChange) {
        RetranslateUI();
    }

    QWidget::changeEvent(event);
}

void ConfigureGraphicsAdvanced::RetranslateUI() {
    ui->retranslateUi(this);
    if (redline_page) {
        redline_page->setAccessibleName(tr("Rekka Graphics"));
    }
}

void ConfigureGraphicsAdvanced::ExposeComputeOption() {
    checkbox_enable_compute_pipelines->setVisible(true);
}
