// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

#include <QFontMetrics>
#include <QHash>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include "game_card.h"
#include "qt_common/config/uisettings.h"
#include "yuzu/game/game_list_p.h"

namespace {

bool HasVisiblePixels(const QPixmap& pixmap) {
    if (pixmap.isNull()) {
        return false;
    }
    if (!pixmap.hasAlphaChannel()) {
        return true;
    }
    const QImage image = pixmap.toImage().convertToFormat(QImage::Format_ARGB32);
    for (int y = 0; y < image.height(); ++y) {
        const auto* scanline = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(scanline[x]) > 0) {
                return true;
            }
        }
    }
    return false;
}

QString FormatRekkaPlayTime(u64 secs) {
    if (secs == 0) {
        return QStringLiteral("Not played yet");
    }
    if (secs < 60) {
        return QStringLiteral("< 1 m played");
    }
    if (secs < 3600) {
        return QStringLiteral("%1 m played").arg(secs / 60);
    }
    return QStringLiteral("%1 h played").arg(secs / 3600);
}

} // namespace

GameCard::GameCard(QObject* parent) : QStyledItemDelegate{parent} {
    setObjectName("GameCard");
}

void GameCard::paint(QPainter* painter, const QStyleOptionViewItem& option,
                     const QModelIndex& index) const {
    if (!index.isValid())
        return;

    constexpr bool rekka_mode = true;
    if (rekka_mode) {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

        const int cell_width = option.rect.width();
        const int fixed_card_width =
            std::clamp(cell_width - (std::max)(0, m_padding), 96, (std::max)(96, cell_width));
        const int side = (std::max)(96, (std::min)(fixed_card_width - 14, option.rect.height() - 56));
        const qreal cx = option.rect.left() + (option.rect.width() - side) * 0.5;
        const qreal cy = option.rect.top() + 8.0;
        const QRectF coverRect(cx, cy, static_cast<qreal>(side), static_cast<qreal>(side));

        if (option.state & QStyle::State_Selected) {
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(QColor(0xef, 0x44, 0x44), 2.5));
            painter->drawRoundedRect(coverRect.adjusted(-4.0, -4.0, 4.0, 4.0), 15.0, 15.0);
        } else if (option.state & QStyle::State_MouseOver) {
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(QColor(0x4a, 0x50, 0x5d), 1.5));
            painter->drawRoundedRect(coverRect.adjusted(-3.0, -3.0, 3.0, 3.0), 14.0, 14.0);
        }

        QPixmap cover = index.data(GameListItemPath::HighResCoverRole).value<QPixmap>();
        if (!HasVisiblePixels(cover)) {
            cover = index.data(Qt::DecorationRole).value<QPixmap>();
        }

        QString title = index.data(GameListItemPath::TitleRole).toString();
        if (title.isEmpty()) {
            title = index.data(Qt::DisplayRole).toString().split(QLatin1Char('\n')).first();
        }

        painter->save();
        QPainterPath clip_path;
        clip_path.addRoundedRect(coverRect, 12.0, 12.0);
        painter->setClipPath(clip_path);

        if (HasVisiblePixels(cover)) {
            QRectF src_rect(0.0, 0.0, static_cast<qreal>(cover.width()),
                            static_cast<qreal>(cover.height()));
            if (cover.width() != cover.height() && cover.width() > 0 && cover.height() > 0) {
                const qreal min_dim = (std::min)(src_rect.width(), src_rect.height());
                src_rect = QRectF((src_rect.width() - min_dim) * 0.5,
                                  (src_rect.height() - min_dim) * 0.5, min_dim, min_dim);
            }
            painter->drawPixmap(coverRect, cover, src_rect);
        } else {
            const u64 program_id = index.data(GameListItemPath::ProgramIdRole).toULongLong();
            const u64 seed =
                program_id != 0
                    ? (program_id ^ (program_id >> 33)) * 0xff51afd7ed558ccdULL
                    : static_cast<u64>(qHash(title));
            static constexpr std::array<std::pair<QRgb, QRgb>, 6> kMattePalettes{{
                {0xff2c3440, 0xff1f252e}, // muted slate
                {0xff2b3835, 0xff1e2725}, // muted sage
                {0xff2d3145, 0xff1f2232}, // muted indigo
                {0xff35333d, 0xff25242c}, // muted plum-slate
                {0xff2a363f, 0xff1e262d}, // muted steel-blue
                {0xff36342f, 0xff262522}, // muted warm charcoal
            }};
            const auto& [top_rgb, bottom_rgb] = kMattePalettes[seed % kMattePalettes.size()];
            QLinearGradient grad(coverRect.topLeft(), coverRect.bottomRight());
            grad.setColorAt(0.0, QColor::fromRgb(top_rgb));
            grad.setColorAt(1.0, QColor::fromRgb(bottom_rgb));
            painter->fillRect(coverRect, grad);

            const QString trimmed_title = title.trimmed();
            if (!trimmed_title.isEmpty()) {
                QFont mono_font = option.font;
                mono_font.setPixelSize(std::max(24, side / 4));
                mono_font.setWeight(QFont::DemiBold);
                painter->setFont(mono_font);
                painter->setPen(QColor(0xc8, 0xcf, 0xda, 90));
                painter->drawText(coverRect, Qt::AlignCenter, trimmed_title.left(1).toUpper());
            }
        }
        painter->restore();

        const int label_x = static_cast<int>(std::round(coverRect.left()));
        const int label_w = static_cast<int>(std::round(coverRect.width()));
        const int title_y = static_cast<int>(std::round(coverRect.bottom())) + 10;

        QFont title_font = option.font;
        const int dpi_y = painter->device() ? painter->device()->logicalDpiY() : 96;
        if (dpi_y > 0) {
            title_font.setPointSizeF(13.5 * 72.0 / static_cast<qreal>(dpi_y));
        } else {
            title_font.setPixelSize(14);
        }
        title_font.setWeight(QFont::DemiBold);
        painter->setFont(title_font);
        painter->setPen(QColor(0xf0, 0xf2, 0xf5));

        const QFontMetrics title_fm(title_font);
        const QString elided_title = title_fm.elidedText(title, Qt::ElideRight, label_w);
        const int title_h = title_fm.height();
        const QRect title_rect(label_x, title_y, label_w, title_h);
        painter->drawText(title_rect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                          elided_title);

        const u64 secs = index.data(GameListItemPath::PlayTimeSecondsRole).toULongLong();
        const QString playtime_text = FormatRekkaPlayTime(secs);

        QFont sub_font = option.font;
        sub_font.setPixelSize(12);
        sub_font.setWeight(QFont::Normal);
        painter->setFont(sub_font);
        painter->setPen(QColor(0x8b, 0x91, 0x9c));

        const QFontMetrics sub_fm(sub_font);
        const QString elided_playtime = sub_fm.elidedText(playtime_text, Qt::ElideRight, label_w);
        const int sub_y = title_y + title_h + 2;
        const QRect sub_rect(label_x, sub_y, label_w, sub_fm.height());
        painter->drawText(sub_rect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                          elided_playtime);

        painter->restore();
        return;
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);

    // Padding, dimensions, alignment...
    const int column = index.row() % m_columns;
    const int cell_width = option.rect.width();
    const int fixed_card_width = cell_width - m_padding;
    const int margins = 8;

    // The gist of it is that this anchors the left and right sides to the edges,
    // while maintaining an even gap between each card.
    // I just smashed random keys into my keyboard until something worked.
    // Don't even bother trying to figure out what the hell this is doing.
    const auto total_row_width = m_columns * cell_width;
    const auto total_gap_space = total_row_width - (margins * 2) - (m_columns * fixed_card_width);
    const auto gap = (m_columns > 1) ? (total_gap_space / (m_columns - 1)) : 0;

    const auto relative_x = margins + (column * (fixed_card_width + gap));
    const auto x_pos = option.rect.left() - (column * cell_width) + static_cast<int>(relative_x);

    // also, add some additional padding here to prevent card overlap
    QRect cardRect(x_pos + 4, option.rect.top() + 4, fixed_card_width - 8, option.rect.height() - margins);

    // colors
    QPalette palette = option.palette;
    QColor backgroundColor = palette.window().color();
    QColor borderColor = palette.dark().color();
    QColor textColor = palette.text().color();

    // if it's selected add a blue background
    if (option.state & QStyle::State_Selected) {
        backgroundColor = palette.highlight().color();
        borderColor = palette.highlight().color().lighter(150);
        textColor = palette.highlightedText().color();
    } else if (option.state & QStyle::State_MouseOver) {
        backgroundColor = backgroundColor.lighter(120);
    }

    // bg
    painter->setBrush(backgroundColor);
    painter->setPen(QPen(borderColor, 1));
    painter->drawRoundedRect(cardRect, 10, 10);

    // icon
    int _iconsize = UISettings::values.game_icon_size.GetValue();
    QSize iconSize(_iconsize, _iconsize);
    QPixmap iconPixmap = index.data(Qt::DecorationRole).value<QPixmap>();

    QRect iconRect;
    if (!iconPixmap.isNull()) {
        QSize scaledSize = iconPixmap.size();
        scaledSize.scale(iconSize, Qt::KeepAspectRatio);

        int x = cardRect.left() + (cardRect.width() - scaledSize.width()) / 2;
        int y = cardRect.top() + margins;

        iconRect = QRect(x, y, scaledSize.width(), scaledSize.height());

        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

        // Put this in a separate thing on the painter stack to prevent clipping the text.
        painter->save();

        // round image edges
        QPainterPath path;
        path.addRoundedRect(iconRect, 10, 10);
        painter->setClipPath(path);

        painter->drawPixmap(iconRect, iconPixmap);

        painter->restore();
    } else {
        // if there is no icon just draw a blank rect
        iconRect = QRect(cardRect.left() + margins, cardRect.top() + margins, _iconsize, _iconsize);
    }

    if (UISettings::values.show_game_name.GetValue()) {
        // padding + text
        QRect textRect = cardRect;
        textRect.setTop(iconRect.bottom() + margins);
        textRect.adjust(margins, 0, -margins, -margins);

        // We are already crammed on space, ignore the row 2
        QString title = index.data(Qt::DisplayRole).toString();
        title = title.split(QLatin1Char('\n')).first();

        // now draw text
        painter->setPen(textColor);
        QFont font = option.font;
        font.setBold(true);

        // TODO(crueter): fix this abysmal scaling
        font.setPixelSize(1.5 + (std::max)(10.0, std::sqrt(_iconsize)));

        // TODO(crueter): elide mode
        painter->setFont(font);

        painter->drawText(textRect, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, title);
    }

    painter->restore();
}

QSize GameCard::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const {
    return m_size;
}

void GameCard::setSize(const QSize& newSize, const int padding, const int columns) {
    m_size = newSize;
    m_padding = padding;
    m_columns = columns;
}
