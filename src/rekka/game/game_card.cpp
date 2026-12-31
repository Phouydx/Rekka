// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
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
#include "qt_common/game_list/game_list_p.h"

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

QPixmap GameCard::RoundedCover(const QPixmap& cover, int side, qreal ratio) const {
    if (cover.isNull()) {
        return {};
    }
    const QString key =
        QStringLiteral("%1 %2 %3").arg(cover.cacheKey()).arg(side).arg(ratio);
    if (const QPixmap* known = m_covers.object(key)) {
        return *known;
    }
    auto rounded = std::make_unique<QPixmap>();
    if (HasVisiblePixels(cover)) {
        const int pixels = static_cast<int>(std::ceil(side * ratio));
        *rounded = QPixmap(pixels, pixels);
        rounded->setDevicePixelRatio(ratio);
        rounded->fill(Qt::transparent);
        QPainter painter(rounded.get());
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const QRectF target(0.0, 0.0, side, side);
        QPainterPath clip_path;
        clip_path.addRoundedRect(target, 12.0, 12.0);
        painter.setClipPath(clip_path);
        // The middle of a cover that isn't square
        const qreal length = (std::min)(cover.width(), cover.height());
        painter.drawPixmap(target, cover,
                           QRectF((cover.width() - length) * 0.5, (cover.height() - length) * 0.5,
                                  length, length));
    }
    const QPixmap result = *rounded;
    const int cost = 1 + result.width() * result.height() / 256;
    m_covers.insert(key, rounded.release(), cost);
    return result;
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

        QRect cell = option.rect;
        if (m_columns < 1) {
            // The carousel's cells are as high as the window: keep the card in the middle
            const int content_height = std::min(m_contentSize.height(), cell.height());
            cell.setTop(cell.top() + (cell.height() - content_height) / 2);
            cell.setHeight(content_height);
        }
        const int cell_width = cell.width();
        const int fixed_card_width =
            std::clamp(cell_width - (std::max)(0, m_padding), 96, (std::max)(96, cell_width));
        const int side = (std::max)(96, (std::min)(fixed_card_width - 14, cell.height() - 56));
        const qreal cx = cell.left() + (cell.width() - side) * 0.5;
        const qreal cy = cell.top() + 8.0;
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

        const qreal ratio = painter->device()->devicePixelRatioF();
        QPixmap cover = RoundedCover(
            index.data(GameListItemPath::HighResCoverRole).value<QPixmap>(), side, ratio);
        if (cover.isNull()) {
            cover = RoundedCover(index.data(Qt::DecorationRole).value<QPixmap>(), side, ratio);
        }

        QString title = index.data(GameListItemPath::TitleRole).toString();
        if (title.isEmpty()) {
            title = index.data(Qt::DisplayRole).toString().split(QLatin1Char('\n')).first();
        }

        if (!cover.isNull()) {
            painter->drawPixmap(coverRect.topLeft(), cover);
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
            painter->setPen(Qt::NoPen);
            painter->setBrush(grad);
            painter->drawRoundedRect(coverRect, 12.0, 12.0);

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
        painter->setPen(QColor(0xb9, 0xbe, 0xc8));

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

    constexpr int cardCornerRadius = 10;

    const QRect cardRect = getCardRect(option, index);

    QPalette palette = option.palette;
    QColor backgroundColor = palette.window().color();
    QColor borderColor = palette.dark().color();
    QColor textColor = palette.text().color();

    // highlight on select or hover
    if (option.state & QStyle::State_Selected) {
        backgroundColor = palette.highlight().color();
        borderColor = palette.highlight().color().lighter(150);
        textColor = palette.highlightedText().color();
    } else if (option.state & QStyle::State_MouseOver) {
        backgroundColor = backgroundColor.lighter(120);
    }

    painter->setBrush(backgroundColor);
    painter->setPen(QPen(borderColor, 1));
    painter->drawRoundedRect(cardRect, cardCornerRadius, cardCornerRadius);

    const u32 icon_size = UISettings::values.game_icon_size.GetValue();
    QPixmap icon_pixmap = index.data(Qt::DecorationRole).value<QPixmap>();

    QRect iconRect;
    if (!icon_pixmap.isNull()) {
        QSize scaled = icon_pixmap.size();
        scaled.scale(icon_size, icon_size, Qt::KeepAspectRatio);

        iconRect = {cardRect.left() + (cardRect.width() - scaled.width()) / 2,
                    cardRect.top() + cardMargin - 1, scaled.width(), scaled.height()};

        painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

        painter->save();
        QPainterPath clip_path;
        clip_path.addRoundedRect(iconRect, cardCornerRadius, cardCornerRadius);
        painter->setClipPath(clip_path);
        painter->drawPixmap(iconRect, icon_pixmap);
        painter->restore();
    } else {
        iconRect = {cardRect.left() + cardMargin, cardRect.top() + cardMargin,
                    static_cast<int>(icon_size), static_cast<int>(icon_size)};
    }

    if (UISettings::values.show_game_name.GetValue()) {
        QRect textRect = cardRect;
        textRect.setTop(iconRect.bottom() + cardMargin);
        textRect.adjust(cardMargin, 0, -cardMargin, -cardMargin);

        QString title = index.data(Qt::DisplayRole).toString().split(QLatin1Char('\n')).first();

        painter->setPen(textColor);
        QFont font = option.font;
        font.setBold(true);
        font.setPixelSize(std::max(11.0, std::sqrt(static_cast<double>(icon_size))));
        painter->setFont(font);

        painter->drawText(textRect, Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, title);
    }

    painter->restore();
}

QRect GameCard::getCardRect(const QStyleOptionViewItem& option, const QModelIndex& index) const {
    const int cell_width = option.rect.width();

    const int card_width = cell_width - m_padding;

    int card_left, card_top, card_height;

    if (m_columns >= 1) {
        // grid mode

        // center everything in-line, such that the leftmost and rightmost cards
        // have ~ equal padding to the edge of the viewport
        // spacing between each card is larger, but equal to each other
        const int column = index.row() % m_columns;

        const int row_width = m_columns * cell_width;
        const int total_gap = row_width - cardMargin * 2 - m_columns * card_width;
        const int gap = (m_columns > 1) ? (total_gap / (m_columns - 1)) : 0;
        card_left =
            option.rect.left() - column * cell_width + cardMargin + column * (card_width + gap) + 4;

        // fill cell vertically
        card_top = option.rect.top() + cardMargin;
        card_height = option.rect.height() - cardMargin - 1;
    } else {
        // carousel mode
        card_left = option.rect.left() + cardMargin + 4;

        // the delegate itself takes up the full height, but the card itself
        // gets centered
        const int content_height = m_contentSize.height() - cardMargin;
        const int cell_height = option.rect.height();

        card_height = std::min(content_height, cell_height - cardMargin * 2) - 1;
        card_top = option.rect.top() + (cell_height - card_height) / 2;
    }

    return QRect(card_left, card_top, card_width - cardMargin, card_height);
}

bool GameCard::hitTest(const QPoint& point, const QModelIndex& index, const QWidget* widget,
                       const QRect& cellRect) const {
    QStyleOptionViewItem option;
    option.initFrom(widget);
    option.rect = cellRect;
    return getCardRect(option, index).contains(point);
}

QSize GameCard::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const {
    return m_size;
}

void GameCard::setSize(const QSize& newSize, const QSize& contentSize, const int padding,
                       const int columns) {
    m_size = newSize;
    m_contentSize = contentSize;
    m_padding = padding;
    m_columns = columns;
}
