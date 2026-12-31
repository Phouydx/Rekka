// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <utility>

#include <QCursor>
#include <QEvent>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QtConcurrentRun>
#include <QWidget>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h
#include <dwmapi.h>
#endif

#include "qt_common/config/uisettings.h"
#include "rekka/shell/flow_background.h"
#include "rekka/shell/flow_field.h"

namespace RekkaUI {

namespace {
/// Screens faster than this show each picture two or more times.
constexpr std::chrono::microseconds kShortestFrame{10500};
constexpr int kStripPixels = 32 * 1024;
/// The light drifts less than a pixel in this time, so drawing it more often shows nothing new.
constexpr double kLightStep = 1.0 / 30.0;
/// A picture for a large screen has to be ready well before the next one is due.
constexpr int kShares = 4;

/// Qt shares larger areas out to many threads. Waking them for every frame takes several times as
/// much processor time as painting the area in strips on this one.
template <typename Function>
void ForEachStrip(const QRect& area, qreal ratio, Function&& paint) {
    const int height =
        (std::max)(1, static_cast<int>(kStripPixels / (area.width() * ratio * ratio)));
    for (int y = area.top(); y <= area.bottom(); y += height) {
        paint(QRect(area.left(), y, area.width(), (std::min)(height, area.bottom() + 1 - y)));
    }
}

/// How much of the light is left at a height from 0 to 1, as the shading in Paint() has it.
double Visible(const FlowBackground::Look& look, double y) {
    y = std::clamp(y, 0.0, 1.0);
    switch (look.fade) {
    case FlowBackground::Fade::Band:
        return look.strength * (std::max)(0.0, 1.0 - std::abs(y - 0.5) / 0.28);
    case FlowBackground::Fade::None:
        break;
    }
    return look.strength;
}

/// Windows has a switch for people who don't want things to move.
bool SystemAllowsMotion() {
#ifdef _WIN32
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    return enabled != FALSE;
#else
    return true;
#endif
}

/// Waits until the screen shows the next picture.
void WaitForScreen() {
#ifdef _WIN32
    const auto before = std::chrono::steady_clock::now();
    if (SUCCEEDED(DwmFlush())) {
        // Without a screen it may come back at once.
        if (std::chrono::steady_clock::now() - before < std::chrono::microseconds{200}) {
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
        return;
    }
#endif
    std::this_thread::sleep_for(std::chrono::milliseconds{16});
}

Flow::Color ToFlow(const QColor& color) {
    return {color.redF(), color.greenF(), color.blueF()};
}
} // namespace

FlowBackground::FlowBackground(QWidget* area_) : QObject(area_), area{area_} {
    pool.setMaxThreadCount(1);
    pool.setThreadPriority(QThread::LowPriority);
    helpers.setMaxThreadCount(kShares - 1);
    helpers.setThreadPriority(QThread::LowPriority);
    connect(&drawing, &QFutureWatcherBase::finished, this, &FlowBackground::ShowDrawn);
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this,
            &FlowBackground::UpdateRunning);
}

FlowBackground::~FlowBackground() {
    pace = {};
    pool.waitForDone();
}

FlowBackground::Stop FlowBackground::Shade(double at, int percent) {
    return {at, QColor(0x0a, 0x07, 0x08, percent * 255 / 100)};
}

FlowBackground::Look FlowBackground::SideLook() {
    return {.washes = {{Shade(0.0, 70)}}};
}

bool FlowBackground::IsEnabled() {
    return UISettings::values.animated_background.GetValue();
}

void FlowBackground::Attach(QWidget* surface, const Look& look) {
    Watch(surface, look, false);
}

void FlowBackground::AttachSelfPainted(QWidget* surface, const Look& look) {
    Watch(surface, look, true);
}

void FlowBackground::SetLook(QWidget* surface, const Look& look) {
    const auto it = std::ranges::find(surfaces, surface, &Surface::widget);
    if (it != surfaces.end()) {
        it->look = look;
        surface->update();
    }
}

void FlowBackground::Watch(QWidget* surface, const Look& look, bool self_painted) {
    surfaces.push_back({surface, look, self_painted});
    surface->installEventFilter(this);
    ApplyEnabled(surfaces.back());
    connect(surface, &QObject::destroyed, this, [this, surface] {
        std::erase_if(surfaces, [surface](const Surface& s) { return s.widget == surface; });
    });
}

bool FlowBackground::eventFilter(QObject* watched, QEvent* event) {
    // While it runs, this sees the events of the whole program. Movements come to whichever window
    // is below the pointer, and parts of the main window are windows of their own.
    if (watched->isWindowType()) {
        if (event->type() == QEvent::MouseMove || event->type() == QEvent::Enter) {
            PointerAt(static_cast<const QSinglePointEvent*>(event)->globalPosition());
        }
        return false;
    }
    switch (event->type()) {
    case QEvent::Paint: {
        const auto it = std::ranges::find(surfaces, watched, &Surface::widget);
        if (it == surfaces.end() || it->self_painted || !IsEnabled()) {
            break;
        }
        QPainter painter(it->widget);
        Paint(painter, it->widget);
        return true;
    }
    case QEvent::Show:
        // The widget counts as visible only after this event.
        QMetaObject::invokeMethod(this, &FlowBackground::UpdateRunning, Qt::QueuedConnection);
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

FlowBackground::Job FlowBackground::MakeJob(const Surface& surface) const {
    const QWidget* const widget = surface.widget;
    const QSizeF whole = area->size();
    const QPointF origin = widget->mapTo(area, QPoint(0, 0));
    if (widget->rect().isEmpty() || whole.isEmpty()) {
        return {};
    }
    // The picture keeps its shape, and its lower right corner is always there.
    constexpr double picture_width = Flow::kScreenWidth / Flow::kScreenHeight;
    const double scale = 1.0 / (std::max)(whole.width() / picture_width, whole.height());
    const double left = picture_width - whole.width() * scale;
    const double top = 1.0 - whole.height() * scale;
    const double ratio = widget->devicePixelRatioF();
    Job job{
        .view = {.width = static_cast<int>(std::ceil(widget->width() * ratio)),
                 .height = static_cast<int>(std::ceil(widget->height() * ratio)),
                 .left = left + origin.x() * scale,
                 .top = top + origin.y() * scale,
                 .step = scale / ratio},
        .embers = embers.All(),
        .origin = origin,
        .unit = whole.height(),
        .ratio = ratio,
        .look = surface.look,
        .time = std::floor(light_time / kLightStep) * kLightStep,
    };
    if (job.Fits(surface.job) && job.time == surface.job.time) {
        job.backdrop = surface.job.backdrop;
    }
    return job;
}

bool FlowBackground::Job::Fits(const Job& other) const {
    return view == other.view && look == other.look;
}

QImage FlowBackground::DrawBackdrop(const Job& job) {
    if (job.view.width <= 0 || job.view.height <= 0) {
        return {};
    }
    Flow::Shading shading{.columns = Flow::Tint(job.view.width),
                          .rows = Flow::Tint(job.view.height)};
    const Flow::Color base = ToFlow(job.look.base);
    for (int y = 0; y < job.view.height; ++y) {
        const double visible = Visible(job.look, (y + 0.5) / job.view.height);
        shading.rows.Cover(static_cast<std::size_t>(y), base, static_cast<float>(1.0 - visible));
    }
    for (const std::vector<Stop>& wash : job.look.washes) {
        if (wash.empty()) {
            continue;
        }
        std::size_t next = 0;
        for (int x = 0; x < job.view.width; ++x) {
            const double at = (x + 0.5) / job.view.width;
            while (next < wash.size() && wash[next].at < at) {
                ++next;
            }
            const Stop& to = wash[(std::min)(next, wash.size() - 1)];
            const Stop& from = wash[next > 0 ? next - 1 : 0];
            const float part =
                to.at > from.at
                    ? static_cast<float>(std::clamp((at - from.at) / (to.at - from.at), 0.0, 1.0))
                    : 1.0f;
            const Flow::Color a = ToFlow(from.color);
            const Flow::Color b = ToFlow(to.color);
            const auto mix = [part](float first, float second) {
                return first + (second - first) * part;
            };
            shading.columns.Cover(static_cast<std::size_t>(x),
                                  {mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b)},
                                  mix(from.color.alphaF(), to.color.alphaF()));
        }
    }

    QImage picture(job.view.width, job.view.height, QImage::Format_RGB32);
    if (picture.isNull()) {
        return {};
    }
    // Rows of 32 bit pixels have no gaps between them.
    const std::span pixels(reinterpret_cast<std::uint32_t*>(picture.bits()),
                           static_cast<std::size_t>(job.view.width) *
                               static_cast<std::size_t>(job.view.height));
    const auto draw_share = [&](int share) {
        Flow::RenderRows(pixels, job.view, job.time, shading, job.view.height * share / kShares,
                         job.view.height * (share + 1) / kShares);
    };
    std::array<QFuture<void>, kShares - 1> others;
    for (int i = 0; i < kShares - 1; ++i) {
        others[static_cast<std::size_t>(i)] =
            QtConcurrent::run(&helpers, [&draw_share, i] { draw_share(i + 1); });
    }
    draw_share(0);
    for (QFuture<void>& other : others) {
        other.waitForFinished();
    }
    return picture;
}

QImage FlowBackground::Draw(Job& job) {
    if (job.backdrop.isNull()) {
        job.backdrop = DrawBackdrop(job);
    }
    if (job.backdrop.isNull()) {
        return {};
    }
    QImage picture = job.backdrop.copy();
    if (picture.isNull()) {
        return {};
    }
    const std::span pixels(reinterpret_cast<std::uint32_t*>(picture.bits()),
                           static_cast<std::size_t>(job.view.width) *
                               static_cast<std::size_t>(job.view.height));
    for (const Flow::Ember& ember : job.embers) {
        const double x = (ember.x * job.unit - job.origin.x()) * job.ratio;
        const double y = (ember.y * job.unit - job.origin.y()) * job.ratio;
        const double visible = Visible(job.look, y / job.view.height);
        Flow::DrawEmber(pixels, job.view.width, job.view.height, static_cast<float>(x),
                        static_cast<float>(y), static_cast<float>(ember.radius * job.ratio),
                        ember.Alpha() * static_cast<float>(visible), ember.warmth);
    }
    picture.setDevicePixelRatio(job.ratio);
    return picture;
}

void FlowBackground::Paint(QPainter& painter, const QWidget* widget) {
    const auto it = std::ranges::find(surfaces, widget, &Surface::widget);
    if (it == surfaces.end()) {
        return;
    }
    if (embers.All().empty()) {
        embers.Advance(0.0, Aspect(), stir);
    }
    // New, or another size than the last picture: that can't wait for the other thread.
    Job job = MakeJob(*it);
    if (it->picture.isNull() || !job.Fits(it->job)) {
        it->picture = Draw(job);
        it->job = std::move(job);
    }
    if (it->picture.isNull()) {
        return;
    }
    painter.save();
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    ForEachStrip(widget->rect(), it->job.ratio, [&](const QRect& strip) {
        painter.setClipRect(strip);
        painter.drawImage(QPointF(0.0, 0.0), it->picture);
    });
    painter.restore();
}

void FlowBackground::SetPaused(bool paused_) {
    paused = paused_;
    UpdateRunning();
}

void FlowBackground::ApplyEnabled(const Surface& surface) {
    // The background leaves no gaps, so Qt can skip what is below it.
    surface.widget->setAttribute(Qt::WA_OpaquePaintEvent, surface.self_painted || IsEnabled());
}

void FlowBackground::Refresh() {
    UpdateRunning();
    for (const Surface& surface : surfaces) {
        ApplyEnabled(surface);
        surface.widget->update();
    }
}

double FlowBackground::Aspect() const {
    return static_cast<double>(area->width()) / (std::max)(1, area->height());
}

void FlowBackground::KeepPace(std::stop_token stop) {
    auto shown = Clock::now();
    while (!stop.stop_requested()) {
        WaitForScreen();
        const auto now = Clock::now();
        if (now - shown < kShortestFrame) {
            continue;
        }
        shown = now;
        if (!asked.exchange(true)) {
            QMetaObject::invokeMethod(this, [this, now] { Tick(now); }, Qt::QueuedConnection);
        }
    }
}

void FlowBackground::UpdateRunning() {
    const bool visible =
        std::ranges::any_of(surfaces, [](const Surface& s) { return s.widget->isVisible(); });
    const bool run = visible && !paused && !area->window()->isMinimized() && IsEnabled() &&
                     QGuiApplication::applicationState() == Qt::ApplicationActive &&
                     SystemAllowsMotion();
    if (run == running) {
        return;
    }
    running = run;
    if (run) {
        last = Clock::now();
        pace = std::jthread([this](std::stop_token stop) { KeepPace(stop); });
        qApp->installEventFilter(this);
    } else {
        pace = {};
        qApp->removeEventFilter(this);
    }
}

void FlowBackground::PointerAt(const QPointF& global) {
    const QPointF at = area->mapFromGlobal(global);
    if (QRectF(area->rect()).contains(at)) {
        stir.MoveTo(at.x() / area->height(), at.y() / area->height());
    } else {
        stir.Leave();
    }
}

void FlowBackground::Tick(Clock::time_point now) {
    asked = false;
    // Nothing reports every way a window can disappear, so this looks again.
    UpdateRunning();
    if (!running || busy) {
        return;
    }
    // Not every movement comes as an event, and none does over another program.
    if (const QPoint at = QCursor::pos(); at != pointer) {
        pointer = at;
        PointerAt(at);
    }
    // One that was asked for before a pause can still arrive after it.
    const double seconds = (std::max)(0.0, std::chrono::duration<double>(now - last).count());
    last = (std::max)(last, now);
    stir.Advance(seconds);
    embers.Advance(seconds, Aspect(), stir);
    // After a pause it goes on from where it was.
    light_time += (std::min)(seconds, 0.05);

    std::vector<Drawn> jobs;
    for (const Surface& surface : surfaces) {
        if (surface.widget->isVisible()) {
            jobs.push_back({surface.widget, MakeJob(surface), {}});
        }
    }
    busy = true;
    drawing.setFuture(QtConcurrent::run(&pool, [this, jobs = std::move(jobs)]() mutable {
        for (Drawn& drawn : jobs) {
            drawn.picture = Draw(drawn.job);
        }
        return std::move(jobs);
    }));
}

void FlowBackground::ShowDrawn() {
    busy = false;
    for (Drawn& drawn : drawing.future().takeResult()) {
        // The widget may be gone or have changed since.
        const auto it = std::ranges::find(surfaces, drawn.widget, &Surface::widget);
        if (it != surfaces.end() && !drawn.picture.isNull()) {
            it->picture = std::move(drawn.picture);
            it->job = std::move(drawn.job);
            it->widget->update();
        }
    }
}

} // namespace RekkaUI
