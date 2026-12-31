// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QIcon>
#include <QPainter>
#include <QWindow>

#include "rekka/shell/flow_background.h"
#include "rekka/shell/opening_screen.h"

namespace RekkaUI {

namespace {
constexpr QColor kPage(0x1c, 0x1f, 0x24);
constexpr int kLogoSize = 128;
constexpr int kLongestWaitMs = 100;
} // namespace

OpeningScreen::OpeningScreen(const QByteArray& geometry, const QRect& fallback)
    : flow{new FlowBackground(this)},
      logo{QIcon(QStringLiteral(":/img/rekka.ico")).pixmap(QSize(kLogoSize, kLogoSize),
                                                           devicePixelRatioF())} {
    setWindowTitle(QStringLiteral("Rekka"));
    setGeometry(fallback);
    restoreGeometry(geometry);
    // The main window doesn't start in full screen either.
    setWindowState(windowState() & ~(Qt::WindowFullScreen | Qt::WindowMinimized));
    flow->AttachSelfPainted(this, {.base = kPage});
}

void OpeningScreen::ShowNow() {
    show();
    // Windows drops what is painted before the window is on the screen, and tells about that with
    // an event. It normally is there at once.
    QElapsedTimer waited;
    waited.start();
    do {
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 10);
    } while (!(painted && windowHandle()->isExposed()) && waited.elapsed() < kLongestWaitMs);
    repaint();
}

void OpeningScreen::paintEvent(QPaintEvent*) {
    painted = true;
    QPainter painter(this);
    if (FlowBackground::IsEnabled()) {
        flow->Paint(painter, this);
    } else {
        painter.fillRect(rect(), kPage);
    }
    painter.drawPixmap((width() - kLogoSize) / 2, (height() - kLogoSize) / 2, logo);
}

} // namespace RekkaUI
