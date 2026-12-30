// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "rekka/shell/flow_background.h"
#include "rekka/shell/rekka_widgets.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

#include <QAbstractAnimation>
#include <QEasingCurve>
#include <QEnterEvent>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLinearGradient>
#include <QPaintEvent>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QPolygonF>
#include <QPushButton>
#include <QRectF>
#include <QResizeEvent>
#include <QShowEvent>
#include <QStyle>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QtGlobal>
#include <QVBoxLayout>
#include <QVariant>
#include <QVariantAnimation>

namespace {

constexpr qreal kPi = 3.14159265358979323846;

QColor LerpColor(const QColor& from, const QColor& to, qreal t) {
    const qreal clamped = std::clamp(t, 0.0, 1.0);
    const int r = static_cast<int>(std::round(from.red() + (to.red() - from.red()) * clamped));
    const int g =
        static_cast<int>(std::round(from.green() + (to.green() - from.green()) * clamped));
    const int b = static_cast<int>(std::round(from.blue() + (to.blue() - from.blue()) * clamped));
    const int a =
        static_cast<int>(std::round(from.alpha() + (to.alpha() - from.alpha()) * clamped));
    return QColor(r, g, b, a);
}

QFont MakePixelFont(const QWidget* widget, qreal pixel_size, QFont::Weight weight) {
    QFont f = widget != nullptr ? widget->font() : QFont{};
    const int dpi_y = widget != nullptr ? widget->logicalDpiY() : 96;
    if (dpi_y > 0) {
        f.setPointSizeF(pixel_size * 72.0 / static_cast<qreal>(dpi_y));
    } else {
        f.setPixelSize(static_cast<int>(std::round(pixel_size)));
    }
    f.setWeight(weight);
    return f;
}

} // namespace

namespace RekkaUI {

// ============================================================================
// ToggleSwitch
// ============================================================================

ToggleSwitch::ToggleSwitch(QWidget* parent) : QAbstractButton(parent) {
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setFixedSize(sizeHint());

    thumb_anim = new QVariantAnimation(this);
    thumb_anim->setDuration(130);
    thumb_anim->setEasingCurve(QEasingCurve::OutCubic);

    connect(thumb_anim, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        thumb_progress = value.toReal();
        update();
    });

    connect(this, &QAbstractButton::toggled, this,
            [this](bool) { SyncThumbToChecked(isVisible()); });
}

QSize ToggleSwitch::sizeHint() const {
    return QSize(42, 24);
}

QSize ToggleSwitch::minimumSizeHint() const {
    return sizeHint();
}

void ToggleSwitch::checkStateSet() {
    QAbstractButton::checkStateSet();
    SyncThumbToChecked(isVisible());
}

void ToggleSwitch::nextCheckState() {
    QAbstractButton::nextCheckState();
    SyncThumbToChecked(isVisible());
}

void ToggleSwitch::SyncThumbToChecked(bool animate) {
    const qreal target = isChecked() ? 1.0 : 0.0;
    if (!animate) {
        thumb_anim->stop();
        if (!qFuzzyCompare(thumb_progress + 1.0, target + 1.0)) {
            thumb_progress = target;
            update();
        }
        return;
    }

    if (thumb_anim->state() == QAbstractAnimation::Running &&
        qFuzzyCompare(thumb_anim->endValue().toReal() + 1.0, target + 1.0)) {
        return;
    }

    if (qFuzzyCompare(thumb_progress + 1.0, target + 1.0)) {
        thumb_anim->stop();
        return;
    }

    thumb_anim->stop();
    thumb_anim->setStartValue(QVariant(thumb_progress));
    thumb_anim->setEndValue(QVariant(target));
    thumb_anim->start();
}

void ToggleSwitch::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRectF track_rect(0.0, 0.0, static_cast<qreal>(width()), static_cast<qreal>(height()));
    const qreal radius = track_rect.height() * 0.5;

    QColor off_track;
    QColor on_track;
    QColor thumb_color;

    if (!isEnabled()) {
        off_track = QColor(0x2d, 0x31, 0x39);
        on_track = QColor(0x5c, 0x24, 0x27);
        thumb_color = QColor(0x9a, 0xa0, 0xaa);
    } else {
        off_track = hovered ? QColor(0x52, 0x58, 0x65) : QColor(0x46, 0x4b, 0x56);
        if (isDown()) {
            on_track = QColor(0xa8, 0x11, 0x11);
        } else if (hovered) {
            on_track = QColor(0xdc, 0x1e, 0x1e);
        } else {
            on_track = QColor(0xc8, 0x15, 0x15);
        }
        thumb_color = QColor(0xff, 0xff, 0xff);
    }

    const QColor track_color = LerpColor(off_track, on_track, thumb_progress);

    painter.setPen(Qt::NoPen);
    painter.setBrush(track_color);
    painter.drawRoundedRect(track_rect, radius, radius);

    if (hasFocus() && isEnabled()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(0xf0, 0xf2, 0xf5, 190), 1.5));
        painter.drawRoundedRect(track_rect.adjusted(0.75, 0.75, -0.75, -0.75), radius - 0.75,
                                radius - 0.75);
    }

    constexpr qreal kPadding = 3.0;
    constexpr qreal kThumbDiameter = 18.0;
    const qreal travel = track_rect.width() - (kPadding * 2.0) - kThumbDiameter;
    const qreal thumb_x = kPadding + travel * std::clamp(thumb_progress, 0.0, 1.0);
    const qreal thumb_y = (track_rect.height() - kThumbDiameter) * 0.5;

    painter.setPen(Qt::NoPen);
    painter.setBrush(thumb_color);
    painter.drawEllipse(QRectF(thumb_x, thumb_y, kThumbDiameter, kThumbDiameter));
}

void ToggleSwitch::enterEvent(QEnterEvent* event) {
    hovered = true;
    update();
    QAbstractButton::enterEvent(event);
}

void ToggleSwitch::leaveEvent(QEvent* event) {
    hovered = false;
    update();
    QAbstractButton::leaveEvent(event);
}

void ToggleSwitch::changeEvent(QEvent* event) {
    if (event != nullptr && event->type() == QEvent::EnabledChange) {
        update();
    }
    QAbstractButton::changeEvent(event);
}

void ToggleSwitch::showEvent(QShowEvent* event) {
    if (thumb_anim != nullptr && thumb_anim->state() != QAbstractAnimation::Running) {
        thumb_progress = isChecked() ? 1.0 : 0.0;
    }
    QAbstractButton::showEvent(event);
}

// ============================================================================
// SegmentedControl
// ============================================================================

SegmentedControl::SegmentedControl(const QStringList& labels, QWidget* parent) : QFrame(parent) {
    setObjectName(QStringLiteral("RekkaSegmentedControl"));
    setFrameShape(QFrame::StyledPanel);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(3, 3, 3, 3);
    layout->setSpacing(2);

    setStyleSheet(QStringLiteral(
        "QFrame#RekkaSegmentedControl {"
        "    background-color: #131519;"
        "    border: 1px solid #292d36;"
        "    border-radius: 8px;"
        "}"
        "QPushButton#RekkaSegmentButton {"
        "    background-color: transparent;"
        "    border: 1px solid transparent;"
        "    border-radius: 6px;"
        "    padding: 0px 14px;"
        "    min-width: 0px;"
        "    min-height: 26px;"
        "    color: #c2c7d0;"
        "    font-size: 13px;"
        "    font-weight: 500;"
        "    outline: none;"
        "}"
        "QPushButton#RekkaSegmentButton:hover {"
        "    background-color: #242830;"
        "    color: #f0f2f5;"
        "}"
        "QPushButton#RekkaSegmentButton:pressed {"
        "    background-color: #1c2027;"
        "    color: #ffffff;"
        "}"
        "QPushButton#RekkaSegmentButton:checked {"
        "    background-color: #c81515;"
        "    color: #ffffff;"
        "    font-weight: 600;"
        "}"
        "QPushButton#RekkaSegmentButton:checked:hover {"
        "    background-color: #dc1e1e;"
        "    color: #ffffff;"
        "}"
        "QPushButton#RekkaSegmentButton:checked:pressed {"
        "    background-color: #a81111;"
        "    color: #ffffff;"
        "}"
        "QPushButton#RekkaSegmentButton:focus {"
        "    border: 1px solid #ffffff;"
        "}"
        "QPushButton#RekkaSegmentButton:checked:focus {"
        "    border: 1px solid #ffffff;"
        "}"
        "QPushButton#RekkaSegmentButton:disabled {"
        "    background-color: transparent;"
        "    color: #59606d;"
        "}"
        "QPushButton#RekkaSegmentButton:checked:disabled {"
        "    background-color: #5e2528;"
        "    color: #9aa0aa;"
        "}"));

    segment_buttons.reserve(static_cast<std::size_t>(labels.size()));
    for (int i = 0; i < labels.size(); ++i) {
        auto* btn = new QPushButton(labels[i], this);
        btn->setObjectName(QStringLiteral("RekkaSegmentButton"));
        btn->setCheckable(true);
        btn->setAutoDefault(false);
        btn->setDefault(false);
        btn->setFlat(true);
        btn->setFixedHeight(28);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setFocusPolicy(Qt::TabFocus);
        btn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);

        connect(btn, &QPushButton::clicked, this, [this, i]() { setCurrentIndex(i, true); });

        segment_buttons.push_back(btn);
        layout->addWidget(btn);
    }

    if (!segment_buttons.empty()) {
        setCurrentIndex(0, false);
    }
}

int SegmentedControl::currentIndex() const {
    return current_index;
}

void SegmentedControl::setCurrentIndex(int index, bool emit_signal) {
    if (index < 0 || index >= static_cast<int>(segment_buttons.size())) {
        return;
    }

    const bool changed = (current_index != index);
    current_index = index;

    for (std::size_t i = 0; i < segment_buttons.size(); ++i) {
        QPushButton* btn = segment_buttons[i];
        const QSignalBlocker blocker(btn);
        btn->setChecked(static_cast<int>(i) == current_index);
    }

    if (changed && emit_signal) {
        emit currentIndexChanged(current_index);
    }
}

// ============================================================================
// NavRailButton
// ============================================================================

NavRailButton::NavRailButton(NavIcon icon, const QString& label, QWidget* parent)
    : QAbstractButton(parent), nav_icon(icon) {
    setText(label);
    setFixedSize(sizeHint());
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
}

QSize NavRailButton::sizeHint() const {
    return QSize(60, 56);
}

QSize NavRailButton::minimumSizeHint() const {
    return sizeHint();
}

void NavRailButton::SetMuted(bool muted_state) {
    muted = muted_state;
    update();
}

void NavRailButton::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);

    const QRectF bg_rect(0.0, 0.0, static_cast<qreal>(width()), static_cast<qreal>(height()));

    QColor bg_color(Qt::transparent);
    QColor fg_color(0x9a, 0xa0, 0xaa);

    if (!isEnabled()) {
        if (isChecked()) {
            bg_color = QColor(0x5c, 0x24, 0x27);
        }
        fg_color = QColor(0x56, 0x5c, 0x68);
    } else if (muted) {
        if (isDown()) {
            bg_color = QColor(0x18, 0x1b, 0x21);
            fg_color = QColor(0x76, 0x7d, 0x8a);
        } else if (hovered) {
            bg_color = QColor(0x18, 0x1b, 0x20);
            fg_color = QColor(0x6e, 0x75, 0x84);
        } else {
            fg_color = QColor(0x50, 0x56, 0x62);
        }
    } else if (isChecked()) {
        if (isDown()) {
            bg_color = QColor(0xa8, 0x11, 0x11);
        } else if (hovered) {
            bg_color = QColor(0xdc, 0x1e, 0x1e);
        } else {
            bg_color = QColor(0xc8, 0x15, 0x15);
        }
        fg_color = QColor(0xff, 0xff, 0xff);
    } else if (isDown()) {
        bg_color = QColor(0x19, 0x1c, 0x22);
        fg_color = QColor(0xff, 0xff, 0xff);
    } else if (hovered) {
        bg_color = QColor(0x1d, 0x20, 0x26);
        fg_color = QColor(0xe4, 0xe7, 0xec);
    }

    if (bg_color.alpha() > 0) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(bg_color);
        painter.drawRoundedRect(bg_rect, 10.0, 10.0);
    }

    if (hasFocus() && isEnabled() && !isChecked()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(0xc8, 0x15, 0x15, 180), 1.25));
        painter.drawRoundedRect(bg_rect.adjusted(1.0, 1.0, -1.0, -1.0), 9.0, 9.0);
    }

    const QRectF icon_bounds((static_cast<qreal>(width()) - 20.0) * 0.5, 9.0, 20.0, 20.0);
    PaintVectorIcon(painter, nav_icon, icon_bounds, fg_color);

    const QFont label_font =
        MakePixelFont(this, 11.0, isChecked() ? QFont::Medium : QFont::Normal);
    painter.setFont(label_font);
    painter.setPen(fg_color);

    const QRectF label_rect(2.0, 33.0, static_cast<qreal>(width()) - 4.0, 17.0);
    painter.drawText(label_rect, Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextSingleLine, text());
}

void NavRailButton::enterEvent(QEnterEvent* event) {
    hovered = true;
    update();
    QAbstractButton::enterEvent(event);
}

void NavRailButton::leaveEvent(QEvent* event) {
    hovered = false;
    update();
    QAbstractButton::leaveEvent(event);
}

void NavRailButton::changeEvent(QEvent* event) {
    if (event != nullptr && event->type() == QEvent::EnabledChange) {
        update();
    }
    QAbstractButton::changeEvent(event);
}

void NavRailButton::PaintVectorIcon(QPainter& painter, NavIcon icon, const QRectF& bounds,
                                    const QColor& color) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);

    QPen pen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);

    const qreal ox = bounds.left();
    const qreal oy = bounds.top();
    const qreal sx = bounds.width() / 20.0;
    const qreal sy = bounds.height() / 20.0;

    auto pt = [&](qreal x, qreal y) { return QPointF(ox + x * sx, oy + y * sy); };
    auto rc = [&](qreal x, qreal y, qreal w, qreal h) {
        return QRectF(ox + x * sx, oy + y * sy, w * sx, h * sy);
    };

    switch (icon) {
    case NavIcon::Library: {
        const qreal r = 1.6 * (std::min)(sx, sy);
        painter.drawRoundedRect(rc(2.0, 2.0, 6.5, 6.5), r, r);
        painter.drawRoundedRect(rc(11.5, 2.0, 6.5, 6.5), r, r);
        painter.drawRoundedRect(rc(2.0, 11.5, 6.5, 6.5), r, r);
        painter.drawRoundedRect(rc(11.5, 11.5, 6.5, 6.5), r, r);
        break;
    }
    case NavIcon::Mods: {
        const QPolygonF top_diamond{pt(10.0, 2.0), pt(18.0, 6.0), pt(10.0, 10.0), pt(2.0, 6.0)};
        const QPolygonF mid_chevron{pt(2.0, 10.0), pt(10.0, 14.0), pt(18.0, 10.0)};
        const QPolygonF bot_chevron{pt(2.0, 14.0), pt(10.0, 18.0), pt(18.0, 14.0)};
        painter.drawPolygon(top_diamond);
        painter.drawPolyline(mid_chevron);
        painter.drawPolyline(bot_chevron);
        break;
    }
    case NavIcon::Cheats: {
        const QPolygonF bolt{pt(11.2, 1.8), pt(3.5, 11.2),  pt(9.8, 11.2),
                             pt(8.8, 18.2), pt(16.5, 8.8),  pt(10.2, 8.8)};
        painter.drawPolygon(bolt);
        break;
    }
    case NavIcon::Effects: {
        painter.drawEllipse(pt(10.0, 10.0), 3.4 * sx, 3.4 * sy);
        for (int i = 0; i < 8; ++i) {
            const qreal angle = static_cast<qreal>(i) * (kPi * 0.25);
            const qreal cos_a = std::cos(angle);
            const qreal sin_a = std::sin(angle);
            painter.drawLine(pt(10.0 + cos_a * 6.0, 10.0 + sin_a * 6.0),
                             pt(10.0 + cos_a * 8.4, 10.0 + sin_a * 8.4));
        }
        break;
    }
    case NavIcon::Online: {
        painter.drawEllipse(pt(10.0, 10.0), 7.8 * sx, 7.8 * sy);
        painter.drawEllipse(pt(10.0, 10.0), 3.5 * sx, 7.8 * sy);
        painter.drawLine(pt(2.2, 10.0), pt(17.8, 10.0));
        break;
    }
    case NavIcon::Settings: {
        painter.drawLine(pt(2.4, 6.5), pt(10.9, 6.5));
        painter.drawLine(pt(15.5, 6.5), pt(17.6, 6.5));
        painter.drawEllipse(pt(13.2, 6.5), 2.3 * sx, 2.3 * sy);

        painter.drawLine(pt(2.4, 13.5), pt(4.5, 13.5));
        painter.drawLine(pt(9.1, 13.5), pt(17.6, 13.5));
        painter.drawEllipse(pt(6.8, 13.5), 2.3 * sx, 2.3 * sy);
        break;
    }
    case NavIcon::More: {
        painter.drawLine(pt(3.0, 5.5), pt(17.0, 5.5));
        painter.drawLine(pt(3.0, 10.0), pt(17.0, 10.0));
        painter.drawLine(pt(3.0, 14.5), pt(17.0, 14.5));
        break;
    }
    }

    painter.restore();
}

// ============================================================================
// HeroBanner::StatusCell
// ============================================================================

class HeroBanner::StatusCell : public QAbstractButton {
public:
    explicit StatusCell(const QString& key, QWidget* parent = nullptr)
        : QAbstractButton(parent), key_text(key), value_text(QStringLiteral("\u2014")) {
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::TabFocus);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        setAccessibleName(key_text);
        setAccessibleDescription(value_text);
    }

    void SetValue(const QString& value) {
        const QString trimmed = value.trimmed();
        const QString display = trimmed.isEmpty() ? QStringLiteral("\u2014") : trimmed;
        if (value_text == display) {
            return;
        }
        value_text = display;
        setAccessibleDescription(value_text);
        updateGeometry();
        update();
    }

    QSize sizeHint() const override {
        const QFontMetrics key_fm(KeyFont());
        const QFontMetrics val_fm(ValueFont());
        const int text_w =
            (std::max)(key_fm.horizontalAdvance(key_text), val_fm.horizontalAdvance(value_text));
        const int w = text_w + (kPadX * 2);
        const int h = (kPadY * 2) + key_fm.height() + kLineGap + val_fm.height();
        return QSize(w, h);
    }

    QSize minimumSizeHint() const override {
        return sizeHint();
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        Q_UNUSED(event);

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::TextAntialiasing, true);

        const QRectF bounds(0.0, 0.0, static_cast<qreal>(width()), static_cast<qreal>(height()));

        if (isDown()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(255, 255, 255, 26));
            painter.drawRoundedRect(bounds, 6.0, 6.0);
        } else if (hovered) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(255, 255, 255, 15));
            painter.drawRoundedRect(bounds, 6.0, 6.0);
        }

        if (hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor(255, 255, 255, 64), 1.0));
            painter.drawRoundedRect(bounds.adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);
        }

        const QFont key_font = KeyFont();
        const QFont val_font = ValueFont();
        const QFontMetrics key_fm(key_font);
        const QFontMetrics val_fm(val_font);
        const int text_w = (std::max)(0, width() - (kPadX * 2));

        painter.setFont(key_font);
        painter.setPen(QColor(0x8b, 0x91, 0x9c));
        painter.drawText(QRect(kPadX, kPadY, text_w, key_fm.height()),
                         Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, key_text);

        painter.setFont(val_font);
        painter.setPen(QColor(0xf0, 0xf2, 0xf5));
        painter.drawText(QRect(kPadX, kPadY + key_fm.height() + kLineGap, text_w, val_fm.height()),
                         Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, value_text);
    }

    void enterEvent(QEnterEvent* event) override {
        hovered = true;
        update();
        QAbstractButton::enterEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        hovered = false;
        update();
        QAbstractButton::leaveEvent(event);
    }

private:
    static constexpr int kPadX = 6;
    static constexpr int kPadY = 4;
    static constexpr int kLineGap = 2;

    QFont KeyFont() const {
        return MakePixelFont(this, 11.5, QFont::Normal);
    }

    QFont ValueFont() const {
        return MakePixelFont(this, 13.0, QFont::DemiBold);
    }

    QString key_text;
    QString value_text;
    bool hovered = false;
};

// ============================================================================
// HeroBanner
// ============================================================================

HeroBanner::HeroBanner(QWidget* parent)
    : QWidget(parent), ambient_mid(0x26, 0x34, 0x2e), ambient_right(0x8e, 0x88, 0x4e) {
    setObjectName(QStringLiteral("RekkaHeroBanner"));
    setFixedHeight(248);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto* root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(0, 24, 0, 20);
    root_layout->setSpacing(0);

    auto* top_layout = new QVBoxLayout();
    top_layout->setContentsMargins(36, 0, 36, 0);
    top_layout->setSpacing(0);

    eyebrow_label = new QLabel(this);
    eyebrow_label->setObjectName(QStringLiteral("RekkaHeroEyebrow"));
    eyebrow_label->setFont(MakePixelFont(eyebrow_label, 12.5, QFont::Normal));
    eyebrow_label->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    top_layout->addWidget(eyebrow_label);

    top_layout->addSpacing(2);

    title_label = new QLabel(this);
    title_label->setObjectName(QStringLiteral("RekkaHeroTitle"));
    title_label->setFont(MakePixelFont(title_label, 30.0, QFont::Bold));
    title_label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    title_label->setMinimumWidth(0);
    top_layout->addWidget(title_label);

    top_layout->addSpacing(4);

    meta_label = new QLabel(this);
    meta_label->setObjectName(QStringLiteral("RekkaHeroMeta"));
    meta_label->setFont(MakePixelFont(meta_label, 13.5, QFont::Normal));
    meta_label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    meta_label->setMinimumWidth(0);
    top_layout->addWidget(meta_label);

    top_layout->addSpacing(14);

    auto* actions_layout = new QHBoxLayout();
    actions_layout->setContentsMargins(0, 0, 0, 0);
    actions_layout->setSpacing(10);

    play_button = new QPushButton(tr("Play"), this);
    play_button->setObjectName(QStringLiteral("RekkaPlayButton"));
    play_button->setProperty("primary", true);
    play_button->setAutoDefault(false);
    play_button->setDefault(false);
    play_button->setFixedHeight(36);
    play_button->setMinimumWidth(96);
    play_button->setCursor(Qt::PointingHandCursor);
    play_button->setFocusPolicy(Qt::TabFocus);

    mods_button = new QPushButton(tr("Mods"), this);
    mods_button->setObjectName(QStringLiteral("RekkaSecondaryButton"));
    mods_button->setAutoDefault(false);
    mods_button->setDefault(false);
    mods_button->setFixedHeight(36);
    mods_button->setCursor(Qt::PointingHandCursor);
    mods_button->setFocusPolicy(Qt::TabFocus);

    game_settings_button = new QPushButton(tr("Game settings"), this);
    game_settings_button->setObjectName(QStringLiteral("RekkaSecondaryButton"));
    game_settings_button->setAutoDefault(false);
    game_settings_button->setDefault(false);
    game_settings_button->setFixedHeight(36);
    game_settings_button->setCursor(Qt::PointingHandCursor);
    game_settings_button->setFocusPolicy(Qt::TabFocus);

    actions_layout->addWidget(play_button);
    actions_layout->addWidget(mods_button);
    actions_layout->addWidget(game_settings_button);
    actions_layout->addStretch(1);

    top_layout->addLayout(actions_layout);
    root_layout->addLayout(top_layout);

    // 10px layout spacing + 4px StatusCell vertical padding = 14px visual gap below buttons
    root_layout->addSpacing(10);

    auto* status_layout = new QHBoxLayout();
    // 30px left margin + 6px StatusCell horizontal padding = 36px flush alignment with hero text
    status_layout->setContentsMargins(30, 0, 30, 0);
    // 6px right pad + 12px spacing + 6px left pad = 24px visual column gap
    status_layout->setSpacing(12);

    const std::array<QString, 6> status_keys{
        tr("Renderer"), tr("GPU mode"),  tr("Console"),
        tr("Filter"),   tr("Smoothing"), tr("Volume"),
    };

    for (std::size_t i = 0; i < status_cells.size(); ++i) {
        auto* cell = new StatusCell(status_keys[i], this);
        status_cells[i] = cell;
        status_layout->addWidget(cell);
        connect(cell, &QAbstractButton::clicked, this, [this, i]() {
            emit StatusItemClicked(static_cast<HeroStatusItem>(i));
        });
    }
    status_layout->addStretch(1);

    root_layout->addLayout(status_layout);
    root_layout->addStretch(1);

    setStyleSheet(QStringLiteral(
        "QLabel#RekkaHeroEyebrow {"
        "    color: #9aa0aa;"
        "    background: transparent;"
        "    border: none;"
        "}"
        "QLabel#RekkaHeroTitle {"
        "    color: #ffffff;"
        "    background: transparent;"
        "    border: none;"
        "}"
        "QLabel#RekkaHeroMeta {"
        "    color: #9aa0aa;"
        "    background: transparent;"
        "    border: none;"
        "}"
        "QPushButton#RekkaPlayButton {"
        "    background-color: #c81515;"
        "    color: #ffffff;"
        "    border: 1px solid transparent;"
        "    border-radius: 7px;"
        "    padding: 0px 22px;"
        "    min-width: 0px;"
        "    min-height: 34px;"
        "    font-size: 13px;"
        "    font-weight: 700;"
        "    outline: none;"
        "}"
        "QPushButton#RekkaPlayButton:hover {"
        "    background-color: #dc1e1e;"
        "    color: #ffffff;"
        "}"
        "QPushButton#RekkaPlayButton:pressed {"
        "    background-color: #a81111;"
        "    color: #ffffff;"
        "}"
        "QPushButton#RekkaPlayButton:focus {"
        "    border: 1px solid #ffffff;"
        "}"
        "QPushButton#RekkaPlayButton:disabled {"
        "    background-color: #3a2224;"
        "    color: #6f7580;"
        "}"
        "QPushButton#RekkaSecondaryButton {"
        "    background-color: #2a2e36;"
        "    color: #eaedf2;"
        "    border: 1px solid #383d46;"
        "    border-radius: 7px;"
        "    padding: 0px 18px;"
        "    min-width: 0px;"
        "    min-height: 34px;"
        "    font-size: 13px;"
        "    font-weight: 500;"
        "    outline: none;"
        "}"
        "QPushButton#RekkaSecondaryButton:hover {"
        "    background-color: #343943;"
        "    border: 1px solid #444a56;"
        "    color: #ffffff;"
        "}"
        "QPushButton#RekkaSecondaryButton:pressed {"
        "    background-color: #23272e;"
        "    border: 1px solid #383d46;"
        "    color: #eaedf2;"
        "}"
        "QPushButton#RekkaSecondaryButton:focus {"
        "    border: 1px solid #4a5160;"
        "}"
        "QPushButton#RekkaSecondaryButton:disabled {"
        "    background-color: #1f2228;"
        "    border: 1px solid #2b2f38;"
        "    color: #5e6470;"
        "}"
        "QPushButton#RekkaMutedButton {"
        "    background-color: #1b1e24;"
        "    color: #6b7280;"
        "    border: 1px solid #282c35;"
        "    border-radius: 7px;"
        "    padding: 0px 18px;"
        "    min-width: 0px;"
        "    min-height: 34px;"
        "    font-size: 13px;"
        "    font-weight: 500;"
        "    outline: none;"
        "}"
        "QPushButton#RekkaMutedButton:hover {"
        "    background-color: #21252d;"
        "    border: 1px solid #333844;"
        "    color: #8b93a2;"
        "}"
        "QPushButton#RekkaMutedButton:pressed {"
        "    background-color: #181b20;"
        "    border: 1px solid #282c35;"
        "    color: #7c8493;"
        "}"));

    connect(play_button, &QPushButton::clicked, this, &HeroBanner::PlayClicked);
    connect(mods_button, &QPushButton::clicked, this, &HeroBanner::ModsClicked);
    connect(game_settings_button, &QPushButton::clicked, this, &HeroBanner::GameSettingsClicked);
}

void HeroBanner::SetGame(const QString& eyebrow, const QString& title, const QString& meta_line,
                         const QPixmap& cover, bool has_game) {
    eyebrow_label->setText(eyebrow);
    full_title = title;
    full_meta = meta_line;
    UpdateTextElision();

    play_button->setEnabled(has_game);
    mods_button->setEnabled(has_game || mods_muted);
    game_settings_button->setEnabled(has_game);

    const Qt::CursorShape btn_cursor = has_game ? Qt::PointingHandCursor : Qt::ArrowCursor;
    play_button->setCursor(btn_cursor);
    mods_button->setCursor((has_game || mods_muted) ? Qt::PointingHandCursor : Qt::ArrowCursor);
    game_settings_button->setCursor(btn_cursor);

    const auto [mid, right] = ExtractMoodColors(cover);
    ambient_mid = mid;
    ambient_right = right;
    has_cover_colors = !cover.isNull();
    update();
}

void HeroBanner::SetStatusData(const HeroStatusData& status) {
    status_cells[0]->SetValue(status.renderer);
    status_cells[1]->SetValue(status.gpu_mode);
    status_cells[2]->SetValue(status.console_mode);
    status_cells[3]->SetValue(status.filter);
    status_cells[4]->SetValue(status.smoothing);
    status_cells[5]->SetValue(status.volume);
}

void HeroBanner::SetModsMuted(bool muted_state, const QString& tooltip) {
    mods_muted = muted_state;
    if (mods_button == nullptr) {
        return;
    }
    mods_button->setObjectName(muted_state ? QStringLiteral("RekkaMutedButton")
                                           : QStringLiteral("RekkaSecondaryButton"));
    if (!tooltip.isEmpty()) {
        mods_button->setToolTip(tooltip);
    }
    if (muted_state) {
        mods_button->setEnabled(true);
        mods_button->setCursor(Qt::PointingHandCursor);
    }
    mods_button->style()->unpolish(mods_button);
    mods_button->style()->polish(mods_button);
    mods_button->update();
}

void HeroBanner::SetFlow(FlowBackground* flow_background, const QWidget* corner) {
    flow = flow_background;
    flow_corner = corner;
    flow->AttachSelfPainted(this);
}

void HeroBanner::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);

    QPainter painter(this);
    const QRect r = rect();

    const QColor base(0x12, 0x14, 0x17);
    const bool flowing = flow != nullptr && FlowBackground::IsEnabled();

    // The small picture of the background reaches a little over the edge.
    const QRect over_edge = r.adjusted(-100, -100, 100, 100);

    // Over the moving background the colors of the cover are only a tint.
    const auto paint_wash = [&](QPainter& target) {
        QLinearGradient wash(0.0, 0.0, static_cast<qreal>(r.width()), 0.0);
        QColor transparent_mid(ambient_mid.red(), ambient_mid.green(), ambient_mid.blue(), 0);
        QColor mid_stop(ambient_mid.red(), ambient_mid.green(), ambient_mid.blue(),
                        flowing ? 0 : 145);
        QColor right_stop(ambient_right.red(), ambient_right.green(), ambient_right.blue(),
                          flowing ? 50 : 215);

        wash.setColorAt(0.0, transparent_mid);
        wash.setColorAt(0.30, transparent_mid);
        wash.setColorAt(0.64, mid_stop);
        wash.setColorAt(1.0, right_stop);
        target.fillRect(over_edge, wash);
    };

    if (flowing) {
        flow->Paint(painter, this, {.base = base, .corner = flow_corner}, [&](QPainter& layer) {
            // Keeps the texts on the left easy to read.
            QLinearGradient shade(0.0, 0.0, static_cast<qreal>(r.width()), 0.0);
            for (const auto& [at, percent] :
                 {std::pair{0.0, 70}, {0.33, 48}, {0.67, 12}, {1.0, 18}}) {
                shade.setColorAt(at, QColor(0x0a, 0x07, 0x08, percent * 255 / 100));
            }
            layer.fillRect(over_edge, shade);
            if (has_cover_colors) {
                paint_wash(layer);
            }
        });
    } else {
        painter.fillRect(r, base);
        if (r.width() > 0 && r.height() > 0) {
            paint_wash(painter);
        }
    }

    if (flowing) {
        flow->PaintGrain(painter, this);
    }
    painter.fillRect(QRect(0, r.height() - 1, r.width(), 1), QColor(0x22, 0x25, 0x2c));
}

void HeroBanner::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    UpdateTextElision();
}

void HeroBanner::UpdateTextElision() {
    const int avail_width = (std::max)(120, width() - 72);

    const QFontMetrics title_fm(title_label->font());
    const QString elided_title = title_fm.elidedText(full_title, Qt::ElideRight, avail_width);
    title_label->setText(elided_title);
    title_label->setToolTip(elided_title != full_title ? full_title : QString{});

    const QFontMetrics meta_fm(meta_label->font());
    const QString elided_meta = meta_fm.elidedText(full_meta, Qt::ElideRight, avail_width);
    meta_label->setText(elided_meta);
    meta_label->setToolTip(elided_meta != full_meta ? full_meta : QString{});
}

std::pair<QColor, QColor> HeroBanner::ExtractMoodColors(const QPixmap& cover) {
    const QColor fallback_mid(0x2a, 0x14, 0x17);
    const QColor fallback_right(0x8e, 0x1c, 0x1e);

    if (cover.isNull() || cover.width() <= 0 || cover.height() <= 0) {
        return {fallback_mid, fallback_right};
    }

    const QImage small = cover.toImage()
                             .scaled(16, 16, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                             .convertToFormat(QImage::Format_ARGB32);

    float sum_r = 0.0f;
    float sum_g = 0.0f;
    float sum_b = 0.0f;
    float sum_w = 0.0f;

    for (int y = 0; y < small.height(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(small.constScanLine(y));
        for (int x = 0; x < small.width(); ++x) {
            const QRgb px = row[x];
            if (qAlpha(px) < 128) {
                continue;
            }
            const float r = static_cast<float>(qRed(px)) / 255.0f;
            const float g = static_cast<float>(qGreen(px)) / 255.0f;
            const float b = static_cast<float>(qBlue(px)) / 255.0f;

            const float max_c = (std::max)({r, g, b});
            const float min_c = (std::min)({r, g, b});
            const float chroma = max_c - min_c;
            const float luma = 0.299f * r + 0.587f * g + 0.114f * b;

            float weight = 0.15f + chroma * 1.8f;
            if (luma >= 0.15f && luma <= 0.88f) {
                weight += 0.45f * luma;
            } else if (luma < 0.08f) {
                weight *= 0.25f;
            }

            sum_r += r * weight;
            sum_g += g * weight;
            sum_b += b * weight;
            sum_w += weight;
        }
    }

    if (sum_w <= 1e-4f) {
        return {fallback_mid, fallback_right};
    }

    const QColor avg = QColor::fromRgbF(std::clamp(sum_r / sum_w, 0.0f, 1.0f),
                                        std::clamp(sum_g / sum_w, 0.0f, 1.0f),
                                        std::clamp(sum_b / sum_w, 0.0f, 1.0f));

    const float hue = avg.hslHueF();
    const float sat = avg.hslSaturationF();
    const float light = avg.lightnessF();

    if (hue < 0.0f || sat < 0.03f) {
        const QColor slate_mid = QColor::fromHslF(215.0f / 360.0f, 0.12f, 0.22f);
        const QColor slate_right = QColor::fromHslF(215.0f / 360.0f, 0.16f, 0.34f);
        return {slate_mid, slate_right};
    }

    const float right_sat = std::clamp(sat, 0.14f, 0.42f);
    const float right_light = std::clamp(light, 0.26f, 0.46f);
    const QColor right = QColor::fromHslF(hue, right_sat, right_light);

    const float mid_hue = std::fmod(hue + 0.04f, 1.0f);
    const float mid_sat = (std::min)(right_sat * 0.72f, 0.30f);
    const float mid_light = std::clamp(right_light * 0.58f, 0.18f, 0.28f);
    const QColor mid = QColor::fromHslF(mid_hue, mid_sat, mid_light);

    return {mid, right};
}

// ============================================================================
// EmptyLibraryWidget
// ============================================================================

EmptyLibraryWidget::EmptyLibraryWidget(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("RekkaEmptyLibrary"));
    setAttribute(Qt::WA_StyledBackground, true);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(32, 32, 32, 32);
    layout->setSpacing(0);
    layout->addStretch(1);

    auto* icon_label = new QLabel(this);
    icon_label->setObjectName(QStringLiteral("RekkaEmptyIcon"));
    icon_label->setPixmap(QIcon(QStringLiteral(":/img/rekka.ico")).pixmap(64, 64));
    icon_label->setFixedSize(64, 64);
    icon_label->setAlignment(Qt::AlignCenter);
    layout->addWidget(icon_label, 0, Qt::AlignHCenter);

    layout->addSpacing(16);

    auto* title_label = new QLabel(tr("No games in your library"), this);
    title_label->setObjectName(QStringLiteral("RekkaEmptyTitle"));
    title_label->setFont(MakePixelFont(title_label, 18.0, QFont::DemiBold));
    title_label->setAlignment(Qt::AlignCenter);
    layout->addWidget(title_label, 0, Qt::AlignHCenter);

    layout->addSpacing(6);

    auto* subtitle_label =
        new QLabel(tr("Add a folder containing Switch games to get started."), this);
    subtitle_label->setObjectName(QStringLiteral("RekkaEmptySubtitle"));
    subtitle_label->setFont(MakePixelFont(subtitle_label, 13.0, QFont::Normal));
    subtitle_label->setAlignment(Qt::AlignCenter);
    layout->addWidget(subtitle_label, 0, Qt::AlignHCenter);

    layout->addSpacing(20);

    auto* add_button = new QPushButton(tr("Add game folder"), this);
    add_button->setObjectName(QStringLiteral("RekkaAddFolderButton"));
    add_button->setProperty("primary", true);
    add_button->setAutoDefault(false);
    add_button->setDefault(false);
    add_button->setFixedHeight(36);
    add_button->setCursor(Qt::PointingHandCursor);
    add_button->setFocusPolicy(Qt::TabFocus);
    layout->addWidget(add_button, 0, Qt::AlignHCenter);

    layout->addStretch(1);

    setStyleSheet(QStringLiteral(
        "QWidget#RekkaEmptyLibrary {"
        "    background-color: #1c1f24;"
        "    border: none;"
        "}"
        "QLabel#RekkaEmptyIcon,"
        "QLabel#RekkaEmptyTitle,"
        "QLabel#RekkaEmptySubtitle {"
        "    background: transparent;"
        "    border: none;"
        "}"
        "QLabel#RekkaEmptyTitle {"
        "    color: #ffffff;"
        "}"
        "QLabel#RekkaEmptySubtitle {"
        "    color: #8b919c;"
        "}"
        "QPushButton#RekkaAddFolderButton {"
        "    background-color: #c81515;"
        "    color: #ffffff;"
        "    border: 1px solid transparent;"
        "    border-radius: 7px;"
        "    padding: 0px 20px;"
        "    min-width: 0px;"
        "    min-height: 34px;"
        "    font-size: 13px;"
        "    font-weight: 600;"
        "    outline: none;"
        "}"
        "QPushButton#RekkaAddFolderButton:hover {"
        "    background-color: #dc1e1e;"
        "    color: #ffffff;"
        "}"
        "QPushButton#RekkaAddFolderButton:pressed {"
        "    background-color: #a81111;"
        "    color: #ffffff;"
        "}"
        "QPushButton#RekkaAddFolderButton:focus {"
        "    border: 1px solid #ffffff;"
        "}"));

    connect(add_button, &QPushButton::clicked, this, &EmptyLibraryWidget::AddDirectoryClicked);
}

} // namespace RekkaUI
