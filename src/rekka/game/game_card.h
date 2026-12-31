// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QCache>
#include <QPixmap>
#include <QStyledItemDelegate>

/**
 * A stylized "card"-like delegate for the game grid view.
 * Adapted from QML
 */
class GameCard : public QStyledItemDelegate {
    Q_OBJECT
public:
    explicit GameCard(QObject* parent = nullptr);

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;

    QRect getCardRect(const QStyleOptionViewItem &option, const QModelIndex &index) const;

    bool hitTest(const QPoint& point, const QModelIndex& index,
                 const QWidget* widget, const QRect& cellRect) const;

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
    void setSize(const QSize& newSize, const QSize& contentSize, const int padding, const int columns);

private:
    /// The cover cut to a rounded square of `side`, or nothing if none of it can be seen. The cards
    /// are painted again for each picture of the moving background, so this keeps the results.
    QPixmap RoundedCover(const QPixmap& cover, int side, qreal ratio) const;

    static constexpr int cardMargin = 8;

    mutable QCache<QString, QPixmap> m_covers{64 * 1024}; ///< in KiB

    QSize m_size;
    QSize m_contentSize;
    int m_padding;
    int m_columns;
};
