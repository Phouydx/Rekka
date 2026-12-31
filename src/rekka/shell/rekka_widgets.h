// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <utility>
#include <vector>

#include <QAbstractButton>
#include <QColor>
#include <QFrame>
#include <QMetaType>
#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QWidget>

#include "rekka/shell/flow_background.h"

class QEnterEvent;
class QEvent;
class QLabel;
class QPainter;
class QPaintEvent;
class QPushButton;
class QResizeEvent;
class QShowEvent;
class QVariantAnimation;

namespace RekkaUI {

enum class NavIcon {
    Library,
    Mods,
    Cheats,
    Effects,
    Online,
    Settings,
    More,
};

enum class HeroStatusItem {
    Renderer,
    GpuMode,
    Console,
    Filter,
    Smoothing,
    Volume,
};

struct HeroStatusData {
    QString renderer;
    QString gpu_mode;
    QString console_mode;
    QString filter;
    QString smoothing;
    QString volume;
};

class ToggleSwitch : public QAbstractButton {
    Q_OBJECT

public:
    explicit ToggleSwitch(QWidget* parent = nullptr);
    ~ToggleSwitch() override = default;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void checkStateSet() override;
    void nextCheckState() override;
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void SyncThumbToChecked(bool animate);

    QVariantAnimation* thumb_anim = nullptr;
    qreal thumb_progress = 0.0;
    bool hovered = false;
};

class SegmentedControl : public QFrame {
    Q_OBJECT

public:
    explicit SegmentedControl(const QStringList& labels, QWidget* parent = nullptr);
    ~SegmentedControl() override = default;

    int currentIndex() const;
    void setCurrentIndex(int index, bool emit_signal = false);

signals:
    void currentIndexChanged(int index);

private:
    std::vector<QPushButton*> segment_buttons;
    int current_index = -1;
};

class NavRailButton : public QAbstractButton {
    Q_OBJECT

public:
    explicit NavRailButton(NavIcon icon, const QString& label, QWidget* parent = nullptr);
    ~NavRailButton() override = default;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

    void SetMuted(bool muted_state);
    bool IsMuted() const {
        return muted;
    }

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    static void PaintVectorIcon(QPainter& painter, NavIcon icon, const QRectF& bounds,
                                const QColor& color);

    NavIcon nav_icon;
    bool hovered = false;
    bool muted = false;
};

class HeroBanner : public QWidget {
    Q_OBJECT

public:
    explicit HeroBanner(QWidget* parent = nullptr);
    ~HeroBanner() override = default;

    /// Shows the moving background behind `page`, which this is a part of, tinted with the colors
    /// of the selected game.
    void SetFlow(FlowBackground* flow_background, QWidget* page);

    void SetGame(const QString& eyebrow, const QString& title, const QString& meta_line,
                 const QPixmap& cover, bool has_game);
    void SetStatusData(const HeroStatusData& status);
    void SetModsMuted(bool muted_state, const QString& tooltip = {});

signals:
    void PlayClicked();
    void ModsClicked();
    void GameSettingsClicked();
    void StatusItemClicked(RekkaUI::HeroStatusItem item);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    class StatusCell;

    FlowBackground::Look FlowLook() const;
    void UpdateTextElision();
    static std::pair<QColor, QColor> ExtractMoodColors(const QPixmap& cover);

    QLabel* eyebrow_label = nullptr;
    QLabel* title_label = nullptr;
    QLabel* meta_label = nullptr;
    QPushButton* play_button = nullptr;
    QPushButton* mods_button = nullptr;
    QPushButton* game_settings_button = nullptr;
    std::array<StatusCell*, 6> status_cells{};

    QString full_title;
    QString full_meta;
    FlowBackground* flow = nullptr;
    QWidget* flow_page = nullptr;
    bool has_cover_colors = false;
    QColor ambient_mid;
    QColor ambient_right;
    bool mods_muted = false;
};

class EmptyLibraryWidget : public QWidget {
    Q_OBJECT

public:
    explicit EmptyLibraryWidget(QWidget* parent = nullptr);
    ~EmptyLibraryWidget() override = default;

signals:
    void AddDirectoryClicked();
};

} // namespace RekkaUI

Q_DECLARE_METATYPE(RekkaUI::HeroStatusItem)
