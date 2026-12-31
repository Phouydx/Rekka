// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QPixmap>
#include <QWidget>

namespace RekkaUI {

class FlowBackground;

/// The red background with the logo, in place of the main window while that is still being made.
/// Nothing on it moves: the program is busy until it is replaced.
class OpeningScreen : public QWidget {
    Q_OBJECT

public:
    /// `geometry` is what QWidget::saveGeometry() of the main window gave. `fallback` is used
    /// when there is none yet.
    OpeningScreen(const QByteArray& geometry, const QRect& fallback);

    /// Shows it, and returns only after it was painted.
    void ShowNow();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    FlowBackground* flow;
    QPixmap logo;
    bool painted = false;
};

} // namespace RekkaUI
