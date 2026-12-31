// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <QApplication>
#include <QHeaderView>
#include <QScroller>
#include <QScrollerProperties>

#include "qt_common/config/uisettings.h"
#include "qt_common/game_list/game_list_p.h"
#include "qt_common/game_list/model.h"
#include "rekka/game/common.h"
#include "rekka/game/game_tree.h"

GameTree::GameTree(QWidget* parent) : QTreeView{parent} {
    setAlternatingRowColors(true);
    setSelectionMode(QHeaderView::SingleSelection);
    setSelectionBehavior(QHeaderView::SelectRows);
    setVerticalScrollMode(QHeaderView::ScrollPerPixel);
    setHorizontalScrollMode(QHeaderView::ScrollPerPixel);
    setSortingEnabled(true);
    setEditTriggers(QHeaderView::NoEditTriggers);
    setContextMenuPolicy(Qt::CustomContextMenu);
    setAttribute(Qt::WA_AcceptTouchEvents, true);
    setStyleSheet(QStringLiteral("QTreeView{ border: none; }"));

    connect(this, &QTreeView::expanded, this, &GameTree::OnItemExpanded);
    connect(this, &QTreeView::collapsed, this, &GameTree::OnItemExpanded);
}

void GameTree::SetModel(GameListModel* model) {
    QTreeView::setModel(model);
    LoadInterfaceLayout();
    UpdateColumnVisibility(model);
}

void GameTree::OnItemExpanded(const QModelIndex& item) {
    const auto type = item.data(GameListItem::TypeRole).value<GameListItemType>();
    const bool is_dir = type == GameListItemType::CustomDir || type == GameListItemType::SdmcDir ||
                        type == GameListItemType::UserNandDir ||
                        type == GameListItemType::SysNandDir;
    const bool is_fave = type == GameListItemType::Favorites;
    if (!is_dir && !is_fave) {
        return;
    }
    const bool is_expanded = isExpanded(item);
    if (is_fave) {
        UISettings::values.favorites_expanded = is_expanded;
        return;
    }
    const int item_dir_index = item.data(GameListDir::GameDirRole).toInt();
    UISettings::values.game_dirs[item_dir_index].expanded = is_expanded;
}

void GameTree::SaveInterfaceLayout() {
    UISettings::values.gamelist_header_state = header()->saveState();
}

void GameTree::LoadInterfaceLayout() {
    auto* hdr = header();

    if (rekka_style) {
        hdr->setStretchLastSection(false);
        hdr->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        hdr->setMinimumSectionSize(72);
        hdr->setSectionResizeMode(GameListModel::COLUMN_NAME, QHeaderView::Stretch);
        hdr->setSectionResizeMode(GameListModel::COLUMN_FILE_TYPE, QHeaderView::Fixed);
        hdr->setSectionResizeMode(GameListModel::COLUMN_SIZE, QHeaderView::Fixed);
        hdr->setSectionResizeMode(GameListModel::COLUMN_PLAY_TIME, QHeaderView::Fixed);
        hdr->setSectionResizeMode(GameListModel::COLUMN_ADD_ONS, QHeaderView::Interactive);
        hdr->resizeSection(GameListModel::COLUMN_FILE_TYPE, 84);
        hdr->resizeSection(GameListModel::COLUMN_SIZE, 100);
        hdr->resizeSection(GameListModel::COLUMN_PLAY_TIME, 110);
        hdr->resizeSection(GameListModel::COLUMN_ADD_ONS, 220);
        return;
    }

    if (hdr->restoreState(UISettings::values.gamelist_header_state))
        return;

    hdr->resizeSection(GameListModel::COLUMN_NAME, 840);
}

void GameTree::SetRekkaStyle(bool enabled) {
    rekka_style = enabled;
    if (!rekka_style) {
        return;
    }

    setAlternatingRowColors(false);
    setFrameShape(QFrame::NoFrame);
    setWordWrap(false);
    setIndentation(16);
    setAnimated(true);
    setAllColumnsShowFocus(true);
    setMouseTracking(true);
    setStyleSheet(QStringLiteral(
        "QTreeView {"
        "  background: transparent; border: none; outline: none; color: #f0f2f5;"
        "  font-size: 13px; show-decoration-selected: 1;"
        "}"
        "QTreeView::item {"
        "  padding: 8px 10px; border: none; border-bottom: 1px solid #232730;"
        "  color: #f0f2f5;"
        "}"
        "QTreeView::item:hover {"
        "  background: #232730;"
        "}"
        "QTreeView::item:selected {"
        "  background: #282c36; color: #ffffff;"
        "}"
        "QTreeView::item:selected:first {"
        "  border-left: 3px solid #c81515;"
        "}"
        "QHeaderView::section {"
        "  background: #16181c; color: #8b919c; font-size: 11px; font-weight: 600;"
        "  padding: 9px 12px; border: none; border-bottom: 1px solid #262a33;"
        "}"
        "QHeaderView::section:hover { color: #f0f2f5; }"
        "QWidget#qt_scrollarea_vcontainer, QWidget#qt_scrollarea_hcontainer {"
        "  background: transparent;"
        "}"
        "QTreeView QScrollBar:vertical {"
        "  background: transparent; width: 8px; margin: 4px 2px 4px 0px;"
        "}"
        "QTreeView QScrollBar::handle:vertical {"
        "  background: rgba(139, 145, 156, 0.35); border-radius: 4px; min-height: 32px;"
        "}"
        "QTreeView QScrollBar::handle:vertical:hover {"
        "  background: rgba(139, 145, 156, 0.55);"
        "}"
        "QTreeView QScrollBar::add-line:vertical, QTreeView QScrollBar::sub-line:vertical {"
        "  height: 0px;"
        "}"
        "QTreeView QScrollBar::add-page:vertical, QTreeView QScrollBar::sub-page:vertical {"
        "  background: transparent;"
        "}"));
    LoadInterfaceLayout();
}

void GameTree::UpdateColumnVisibility(GameListModel* model) {
    Q_UNUSED(model)
    setColumnHidden(GameListModel::COLUMN_ADD_ONS, !UISettings::values.show_add_ons);
    setColumnHidden(GameListModel::COLUMN_FILE_TYPE, !UISettings::values.show_types);
    setColumnHidden(GameListModel::COLUMN_SIZE, !UISettings::values.show_size);
    setColumnHidden(GameListModel::COLUMN_PLAY_TIME, !UISettings::values.show_play_time);
}

QString GameTree::GetLastFilterResultItem() const {
    QString file_path;

    auto* model = qobject_cast<GameListModel*>(QTreeView::model());
    if (!model)
        return {};

    for (int i = 1; i < model->rowCount() - 1; ++i) {
        const QStandardItem* folder = model->item(i, 0);
        const QModelIndex folder_index = folder->index();
        const int children_count = folder->rowCount();

        for (int j = 0; j < children_count; ++j) {
            if (isRowHidden(j, folder_index)) {
                continue;
            }

            const QStandardItem* child = folder->child(j, 0);
            file_path = child->data(GameListItemPath::FullPathRole).toString();
        }
    }

    return file_path;
}

int GameTree::FilterClosedResultCount(GameListModel* model) {
    int children_total = 0;

    auto hide_favorites_row = UISettings::values.favorited_ids.size() == 0;
    setRowHidden(0, model->invisibleRootItem()->index(), hide_favorites_row);

    for (int i = 1; i < model->rowCount() - 1; ++i) {
        auto* folder = model->item(i, 0);
        const QModelIndex folder_index = folder->index();
        const int children_count = folder->rowCount();
        for (int j = 0; j < children_count; ++j) {
            ++children_total;
            setRowHidden(j, folder_index, false);
        }
    }

    return children_total;
}

void GameTree::ApplyFilter(const QString& edit_filter_text, GameListModel* model) {
    int children_total = 0;
    int result_count = 0;

    if (edit_filter_text.isEmpty()) {
        children_total = FilterClosedResultCount(model);
        emit FilterResultReady(children_total, children_total);
        return;
    }

    setRowHidden(0, model->invisibleRootItem()->index(), true);

    for (int i = 1; i < model->rowCount() - 1; ++i) {
        auto* folder = model->item(i, 0);
        const QModelIndex folder_index = folder->index();
        const int children_count = folder->rowCount();

        for (int j = 0; j < children_count; ++j) {
            ++children_total;

            const QStandardItem* child = folder->child(j, 0);

            if (Rekka::FilterMatches(edit_filter_text, child)) {
                setRowHidden(j, folder_index, false);
                ++result_count;
            } else {
                setRowHidden(j, folder_index, true);
            }
        }
    }

    emit FilterResultReady(result_count, children_total);
}
