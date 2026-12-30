// SPDX-FileCopyrightText: Copyright 2026 Rekka Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <span>

#include <QEvent>
#include <QGuiApplication>
#include <QLinearGradient>
#include <QPainter>
#include <QWidget>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "qt_common/config/uisettings.h"
#include "rekka/shell/flow_background.h"
#include "rekka/shell/flow_field.h"

namespace RekkaUI {

namespace {
constexpr int kFieldWidth = 480;
constexpr int kFieldHeight = 270;
constexpr int kFrameMs = 33;
constexpr int kGrainSize = 256;
constexpr int kStripPixels = 32 * 1024;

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
    case FlowBackground::Fade::Bottom:
        return look.strength * (1.0 - y);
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

/// Faint noise. Without it dark gradients show steps on large screens.
QPixmap MakeGrain() {
    QImage image(kGrainSize, kGrainSize, QImage::Format_ARGB32_Premultiplied);
    std::minstd_rand random{1};
    for (int y = 0; y < kGrainSize; ++y) {
        auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < kGrainSize; ++x) {
            const bool light = random() % 2 != 0;
            row[x] = qPremultiply(light ? qRgba(255, 255, 255, static_cast<int>(random() % 4))
                                        : qRgba(0, 0, 0, static_cast<int>(random() % 10)));
        }
    }
    return QPixmap::fromImage(image);
}
} // namespace

FlowBackground::FlowBackground(QWidget* area_)
    : QObject(area_), area{area_}, frame(kFieldWidth, kFieldHeight, QImage::Format_RGB32),
      grain{MakeGrain()} {
    timer.setInterval(kFrameMs);
    connect(&timer, &QTimer::timeout, this, &FlowBackground::Tick);
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this,
            &FlowBackground::UpdateRunning);
    Tick();
}

bool FlowBackground::IsEnabled() {
    return UISettings::values.animated_background.GetValue();
}

void FlowBackground::Attach(QWidget* surface, const Look& look) {
    Watch(surface, look, false);
}

void FlowBackground::AttachSelfPainted(QWidget* surface) {
    Watch(surface, {}, true);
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
    switch (event->type()) {
    case QEvent::Paint: {
        const auto it = std::ranges::find(surfaces, watched, &Surface::widget);
        if (it == surfaces.end() || it->self_painted || !IsEnabled()) {
            break;
        }
        QPainter painter(it->widget);
        Paint(painter, it->widget, it->look);
        PaintGrain(painter, it->widget);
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

void FlowBackground::Paint(QPainter& painter, const QWidget* surface, const Look& look,
                           const std::function<void(QPainter&)>& shade_over) const {
    const QRect target = surface->rect();
    const QSizeF whole = area->size();
    if (target.isEmpty() || whole.isEmpty()) {
        return;
    }
    const QPointF origin = surface->mapTo(area, QPoint(0, 0));
    const QPointF corner =
        look.corner != nullptr
            ? QPointF(look.corner->mapTo(area, QPoint(look.corner->width(), look.corner->height())))
            : QPointF(whole.width(), whole.height());
    if (corner.x() <= 0.0 || corner.y() <= 0.0) {
        return;
    }

    // Pixels of the small picture for each pixel here. The picture keeps its shape.
    const double scale = 1.0 / (std::max)(corner.x() / kFieldWidth, corner.y() / kFieldHeight);
    const QRectF source(kFieldWidth - (corner.x() - origin.x()) * scale,
                        kFieldHeight - (corner.y() - origin.y()) * scale, target.width() * scale,
                        target.height() * scale);

    // All shading goes into the small picture. Over the full size each layer would cost as much as
    // the picture itself.
    const QRect piece = source.toAlignedRect();
    QImage small_picture = frame.copy(piece);
    QPainter shading(&small_picture);
    shading.translate(source.topLeft() - piece.topLeft());
    shading.scale(scale, scale);
    // The outer pixels of the small picture reach over the edge.
    const QRect over_edge = target.adjusted(-kFieldWidth, -kFieldWidth, kFieldWidth, kFieldWidth);
    const auto cover = [&look](double visible) {
        QColor color = look.base;
        color.setAlphaF(static_cast<float>(1.0 - visible * look.strength));
        return color;
    };
    if (look.fade == Fade::None) {
        if (look.strength < 1.0) {
            shading.fillRect(over_edge, cover(1.0));
        }
    } else {
        QLinearGradient shade(0.0, 0.0, 0.0, target.height());
        if (look.fade == Fade::Band) {
            shade.setColorAt(0.0, cover(0.0));
            shade.setColorAt(0.22, cover(0.0));
            shade.setColorAt(0.5, cover(1.0));
            shade.setColorAt(0.78, cover(0.0));
        } else {
            shade.setColorAt(0.0, cover(1.0));
        }
        shade.setColorAt(1.0, cover(0.0));
        shading.fillRect(over_edge, shade);
    }
    if (shade_over) {
        shade_over(shading);
    }
    shading.end();

    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.save();
    ForEachStrip(target, painter.device()->devicePixelRatio(), [&](const QRect& strip) {
        painter.setClipRect(strip);
        painter.drawImage(QRectF(target), small_picture, source.translated(-piece.topLeft()));
    });
    painter.restore();
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);

    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    const double now = Seconds();
    for (int i = 0; i < Flow::kSparkCount; ++i) {
        const Flow::Spark spark = Flow::SparkAt(i, now);
        const QPointF center(spark.x * whole.width() - origin.x(),
                             spark.y * whole.height() - origin.y());
        const double halo = spark.radius * 3.0;
        if (!QRectF(target).adjusted(-halo, -halo, halo, halo).contains(center)) {
            continue;
        }
        QColor color(255, 196 - static_cast<int>(spark.warmth * 19.0f),
                     176 - static_cast<int>(spark.warmth * 77.0f));
        const float alpha =
            spark.alpha * static_cast<float>(Visible(look, center.y() / target.height()));
        color.setAlphaF(alpha * 0.2f);
        painter.setBrush(color);
        painter.drawEllipse(center, halo, halo);
        color.setAlphaF(alpha);
        painter.setBrush(color);
        painter.drawEllipse(center, spark.radius, spark.radius);
    }
}

void FlowBackground::PaintGrain(QPainter& painter, const QWidget* surface) const {
    // One grain for each pixel of the screen. Enlarging it would be slow.
    const qreal ratio = painter.device()->devicePixelRatio();
    const QRect pixels(0, 0, static_cast<int>(std::ceil(surface->width() * ratio)),
                       static_cast<int>(std::ceil(surface->height() * ratio)));
    painter.save();
    painter.scale(1.0 / ratio, 1.0 / ratio);
    ForEachStrip(pixels, 1.0, [&](const QRect& strip) {
        painter.drawTiledPixmap(strip, grain, QPoint(0, strip.y() % kGrainSize));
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

double FlowBackground::Seconds() const {
    return elapsed + (clock.isValid() ? static_cast<double>(clock.elapsed()) / 1000.0 : 0.0);
}

void FlowBackground::UpdateRunning() {
    const bool visible =
        std::ranges::any_of(surfaces, [](const Surface& s) { return s.widget->isVisible(); });
    const bool run = visible && !paused && !area->window()->isMinimized() && IsEnabled() &&
                     QGuiApplication::applicationState() == Qt::ApplicationActive &&
                     SystemAllowsMotion();
    if (run == timer.isActive()) {
        return;
    }
    if (run) {
        clock.start();
        timer.start();
    } else {
        elapsed = Seconds();
        clock.invalidate();
        timer.stop();
    }
}

void FlowBackground::Tick() {
    if (timer.isActive()) {
        // Nothing reports every way a window can disappear, so this looks again.
        UpdateRunning();
        if (!timer.isActive()) {
            return;
        }
    }
    Flow::Render(std::span(reinterpret_cast<std::uint32_t*>(frame.bits()),
                           static_cast<std::size_t>(kFieldWidth) * kFieldHeight),
                 kFieldWidth, kFieldHeight, Seconds());
    for (const Surface& surface : surfaces) {
        if (surface.widget->isVisible()) {
            surface.widget->update();
        }
    }
}

} // namespace RekkaUI
