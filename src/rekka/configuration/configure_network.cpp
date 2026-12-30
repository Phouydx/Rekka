// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <QtConcurrent/QtConcurrent>
#include "common/settings.h"
#include "core/core.h"
#include "core/internal_network/network_interface.h"
#include "ui_configure_network.h"
#include "rekka/configuration/configure_network.h"

ConfigureNetwork::ConfigureNetwork(const Core::System& system_, QWidget* parent)
    : QWidget(parent), ui(std::make_unique<Ui::ConfigureNetwork>()), system{system_} {
    ui->setupUi(this);
    ui->network_interface->addItem(tr("Automatic"), QString{});
    for (const auto& iface : Network::GetAvailableNetworkInterfaces()) {
        const auto name = QString::fromStdString(iface.name);
        ui->network_interface->addItem(name, name);
    }
    this->SetConfiguration();
}

ConfigureNetwork::~ConfigureNetwork() = default;

void ConfigureNetwork::ApplyConfiguration() {
    Settings::values.network_interface =
        ui->network_interface->currentData().toString().toStdString();
    Settings::values.airplane_mode = ui->airplane_mode->isChecked();
}

void ConfigureNetwork::changeEvent(QEvent* event) {
    if (event->type() == QEvent::LanguageChange) {
        RetranslateUI();
    }

    QWidget::changeEvent(event);
}

void ConfigureNetwork::RetranslateUI() {
    ui->retranslateUi(this);
}

void ConfigureNetwork::SetConfiguration() {
    const bool runtime_lock = !system.IsPoweredOn();
    auto const network_interface =
        QString::fromStdString(Settings::values.network_interface.GetValue());
    auto const airplane_mode = Settings::values.airplane_mode.GetValue();
    if (ui->network_interface->findData(network_interface) < 0) {
        // Keep the choice while the adapter is unplugged.
        ui->network_interface->addItem(tr("%1 (not connected)").arg(network_interface),
                                       network_interface);
    }
    ui->network_interface->setCurrentIndex(ui->network_interface->findData(network_interface));
    ui->network_interface->setEnabled(runtime_lock);
    ui->airplane_mode->setChecked(airplane_mode);
}
