// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <QDialog>

namespace Ui {
class RyujinxDialog;
}

class RyujinxDialog : public QDialog {
    Q_OBJECT

public:
    explicit RyujinxDialog(std::filesystem::path rekka_path, std::filesystem::path ryu_path,
                           QWidget* parent = nullptr);
    ~RyujinxDialog();

private slots:
    void fromRekka();
    void fromRyujinx();

private:
    Ui::RyujinxDialog* ui;
    std::filesystem::path m_rekka;
    std::filesystem::path m_ryu;
};
