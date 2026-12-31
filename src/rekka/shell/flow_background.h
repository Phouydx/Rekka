// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <chrono>
#include <stop_token>
#include <thread>
#include <vector>

#include <QColor>
#include <QFutureWatcher>
#include <QImage>
#include <QObject>
#include <QThreadPool>

#include "rekka/shell/flow_field.h"

class QPainter;
class QWidget;

namespace RekkaUI {

/// Paints the moving red background of one window. Each attached widget shows its part of the same
/// picture, so it goes on from one to the next without a cut. It is drawn for the exact pixels of
/// the screen, by threads of its own, once each time the screen shows a new picture. The light
/// drifts by itself; only the particles give way to the pointer. It only runs while one of the
/// widgets can be seen, the program is in front and nothing has paused it.
class FlowBackground : public QObject {
    Q_OBJECT

public:
    enum class Fade {
        None,
        Band, ///< only visible in the middle, the upper and lower edge are the base color
    };

    struct Stop {
        double at; ///< 0-1
        QColor color;
        bool operator==(const Stop&) const = default;
    };

    struct Look {
        QColor base;           ///< what the background fades to
        double strength = 1.0; ///< 0-1
        Fade fade = Fade::None;
        /// Painted over the light from left to right, one after the other.
        std::vector<std::vector<Stop>> washes{};
        bool operator==(const Look&) const = default;
    };

    /// Keeps texts on the left of a window easy to read.
    static Stop Shade(double at, int percent);

    /// For columns at the left edge, as dark as the page next to them begins.
    static Look SideLook();

    /// `area` is the widget the picture is stretched over.
    explicit FlowBackground(QWidget* area);
    ~FlowBackground() override;

    /// Paints `surface` instead of its own background. With the background switched off in the
    /// settings the surface looks as it did before.
    void Attach(QWidget* surface, const Look& look);

    /// Only keeps `surface` moving. It paints itself with Paint().
    void AttachSelfPainted(QWidget* surface, const Look& look);

    /// Changes the look of an attached widget.
    void SetLook(QWidget* surface, const Look& look);

    void Paint(QPainter& painter, const QWidget* surface);

    void SetPaused(bool paused);

    /// Call after the settings changed.
    void Refresh();

    static bool IsEnabled();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    using Clock = std::chrono::steady_clock;

    /// All that is needed to draw one widget, so that another thread can do it.
    struct Job {
        Flow::View view;
        std::vector<Flow::Ember> embers{};
        QPointF origin{};    ///< of the widget in the window
        double unit = 1.0;   ///< height of the window
        double ratio = 1.0;  ///< pixels of the screen for each one of the widget
        Look look;
        double time = 0.0; ///< of the light, in seconds
        QImage backdrop{}; ///< the light, which is used again until `time` changes

        /// Whether a picture drawn for `other` fits here, at whatever time.
        bool Fits(const Job& other) const;
    };

    struct Surface {
        QWidget* widget;
        Look look;
        bool self_painted;
        Job job{}; ///< what the picture was drawn for
        QImage picture{};
    };

    struct Drawn {
        QWidget* widget;
        Job job;
        QImage picture;
    };

    void Watch(QWidget* surface, const Look& look, bool self_painted);
    /// Asks for a picture each time the screen is ready for one. Runs on a thread of its own, so
    /// that nothing the pointer or the program does changes the beat.
    void KeepPace(std::stop_token stop);
    void Tick(Clock::time_point now);
    void PointerAt(const QPointF& global);
    double Aspect() const;
    void ShowDrawn();
    void UpdateRunning();
    Job MakeJob(const Surface& surface) const;
    QImage DrawBackdrop(const Job& job);
    /// Draws the backdrop too if `job` has none yet.
    QImage Draw(Job& job);
    static void ApplyEnabled(const Surface& surface);

    QWidget* area;
    std::vector<Surface> surfaces;
    QPoint pointer; ///< on the screen, when it was last looked for
    Clock::time_point last; ///< when the particles were last moved on
    bool running = false;
    bool paused = false;
    bool busy = false; ///< a picture is being drawn or waits to be shown
    Flow::Stir stir;
    Flow::Embers embers;
    double light_time = 0.0; ///< how long the light has drifted, in seconds
    QThreadPool pool;
    QThreadPool helpers; ///< share the light with the thread of `pool`
    QFutureWatcher<std::vector<Drawn>> drawing;
    std::atomic<bool> asked = false; ///< for a picture, and Tick() has not run yet
    std::jthread pace;
};

} // namespace RekkaUI
