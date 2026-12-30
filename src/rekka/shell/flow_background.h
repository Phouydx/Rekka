// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <vector>

#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QPixmap>
#include <QTimer>

class QPainter;
class QWidget;

namespace RekkaUI {

/// Paints the moving red background behind several widgets of one window. Widgets with the same
/// corner show their part of one picture. It only runs while one of them can be seen, the program
/// is in front and nothing has paused it.
class FlowBackground : public QObject {
    Q_OBJECT

public:
    enum class Fade {
        None,
        Bottom, ///< blends into the base color at the lower edge
        Band,   ///< only visible in the middle, the upper and lower edge are the base color
    };

    struct Look {
        QColor base;           ///< what the background fades to
        double strength = 1.0; ///< 0-1
        Fade fade = Fade::None;
        /// The picture covers the area up to the lower right corner of this widget, where its glow
        /// is. Without one it covers all of the area.
        const QWidget* corner = nullptr;
    };

    /// `area` is the widget the picture is stretched over.
    explicit FlowBackground(QWidget* area);

    /// Paints `surface` instead of its own background. With the background switched off in the
    /// settings the surface looks as it did before.
    void Attach(QWidget* surface, const Look& look);

    /// Only keeps `surface` moving. It paints itself with Paint().
    void AttachSelfPainted(QWidget* surface);

    /// `shade_over` can paint more large, soft shapes over the light, in the coordinates of
    /// `surface`. It paints on a small picture, so nothing sharp.
    void Paint(QPainter& painter, const QWidget* surface, const Look& look,
               const std::function<void(QPainter&)>& shade_over = {}) const;

    /// Hides the steps in dark gradients. Comes after everything else that is painted.
    void PaintGrain(QPainter& painter, const QWidget* surface) const;

    void SetPaused(bool paused);

    /// Call after the settings changed.
    void Refresh();

    static bool IsEnabled();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct Surface {
        QWidget* widget;
        Look look;
        bool self_painted;
    };

    void Watch(QWidget* surface, const Look& look, bool self_painted);
    void Tick();
    void UpdateRunning();
    static void ApplyEnabled(const Surface& surface);
    double Seconds() const;

    QWidget* area;
    std::vector<Surface> surfaces;
    QTimer timer;
    QElapsedTimer clock;
    double elapsed = 0.0; ///< seconds before the clock was last started
    bool paused = false;
    QImage frame;
    QPixmap grain;
};

} // namespace RekkaUI
