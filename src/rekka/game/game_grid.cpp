// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <QScroller>
#include <QScrollerProperties>

#include "qt_common/config/uisettings.h"
#include "qt_common/game_list/model.h"
#include "rekka/game/common.h"
#include "rekka/game/game_card.h"
#include "rekka/game/game_grid.h"

GameGrid::GameGrid(QWidget* parent) : QListView{parent} {
    m_gameCard = new GameCard(this);
    setItemDelegate(m_gameCard);

    setViewMode(QListView::ListMode);
    setResizeMode(QListView::Fixed);
    setUniformItemSizes(true);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);

    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setContextMenuPolicy(Qt::CustomContextMenu);

    setSpacing(10);
    setWordWrap(true);
    setTextElideMode(Qt::ElideRight);
    setFlow(QListView::LeftToRight);
    setWrapping(true);
}

void GameGrid::SetModel(GameListModel* model) {
    QListView::setModel(model);
    UpdateIconSize();
}

void GameGrid::ApplyFilter(const QString& edit_filter_text, GameListModel* model) {
    int row_count = model->rowCount();

    for (int i = 0; i < row_count; ++i) {
        QStandardItem* item = model->item(i, 0);
        if (!item)
            continue;

        if (Rekka::FilterMatches(edit_filter_text, item)) {
            setRowHidden(i, false);
        } else {
            setRowHidden(i, true);
        }
    }
}

void GameGrid::SetRekkaStyle(bool enabled) {
    const bool changed = rekka_style != enabled;
    rekka_style = enabled;

    if (rekka_style) {
        setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setFrameShape(QFrame::NoFrame);
        setMouseTracking(true);
        viewport()->setAttribute(Qt::WA_Hover, true);
        setStyleSheet(QStringLiteral(
            "QListView { background: transparent; border: none; outline: none; padding: 8px 4px; }"
            "QListView::item { background: transparent; border: none; }"
            "QWidget#qt_scrollarea_vcontainer, QWidget#qt_scrollarea_hcontainer {"
            "  background: transparent;"
            "}"
            "QListView QScrollBar:vertical {"
            "  background: transparent; width: 8px; margin: 4px 2px 4px 0px;"
            "}"
            "QListView QScrollBar::handle:vertical {"
            "  background: rgba(139, 145, 156, 0.35); border-radius: 4px; min-height: 32px;"
            "}"
            "QListView QScrollBar::handle:vertical:hover {"
            "  background: rgba(139, 145, 156, 0.55);"
            "}"
            "QListView QScrollBar::add-line:vertical, QListView QScrollBar::sub-line:vertical {"
            "  height: 0px;"
            "}"
            "QListView QScrollBar::add-page:vertical, QListView QScrollBar::sub-page:vertical {"
            "  background: transparent;"
            "}"));
    } else {
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        setFrameShape(QFrame::StyledPanel);
        setStyleSheet(QString());
    }

    if (changed) {
        setGridSize(QSize());
    }
    UpdateIconSize();
    viewport()->update();
}

void GameGrid::UpdateIconSize() {
    if (rekka_style) {
        constexpr int min_card_width = 204;
        constexpr int card_height = 256;
        constexpr int card_padding = 4;

        const int usable_width = std::max(1, viewport()->width() - 12);
        const int rekka_columns = std::max(1, usable_width / min_card_width);
        const QSize rekka_size(std::max(110, usable_width / rekka_columns), card_height);
        if (gridSize() != rekka_size) {
            setUpdatesEnabled(false);

            setGridSize(rekka_size);
            m_gameCard->setSize(rekka_size, rekka_size, card_padding, rekka_columns);

            setUpdatesEnabled(true);
        }
        return;
    }

    const u32 icon_size = UISettings::values.game_icon_size.GetValue();

    int heightMargin = 0;
    int widthMargin = 80;

    if (UISettings::values.show_game_name) {
        switch (icon_size) {
        case 128:
            heightMargin = 65;
            break;
        case 0:
            widthMargin = 120;
            heightMargin = 120;
            break;
        case 64:
            heightMargin = 77;
            break;
        case 32:
        case 256:
            heightMargin = 81;
            break;
        }
    } else {
        widthMargin = 24;
        heightMargin = 24;
    }

    const int view_width = viewport()->width();

    const double spacing = 0.01;
    const int min_item_width = icon_size + widthMargin;

    int columns = std::max(1, (view_width - 16) / min_item_width);
    int stretched_width = ((view_width) - (spacing * (columns - 1))) / columns;

    QSize grid_size(stretched_width, icon_size + heightMargin);
    if (gridSize() != grid_size) {
        setUpdatesEnabled(false);

        setGridSize(grid_size);
        m_gameCard->setSize(grid_size, grid_size, stretched_width - min_item_width, columns);

        setUpdatesEnabled(true);
    }
}

QModelIndex GameGrid::indexAt(const QPoint& point) const {
    QModelIndex index = QListView::indexAt(point);
    if (!index.isValid())
        return {};
    if (m_gameCard && !m_gameCard->hitTest(point, index, this, visualRect(index)))
        return {};
    return index;
}
