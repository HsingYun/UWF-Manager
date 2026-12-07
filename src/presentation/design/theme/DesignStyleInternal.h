// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QColor>
#include <QIcon>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QStyle>

#include "design/DesignTokens.h"

class QLineEdit;
class QPainter;
class QStyleOption;
class QStyleOptionButton;
class QStyleOptionComboBox;
class QStyleOptionComplex;
class QStyleOptionHeader;
class QStyleOptionProgressBar;
class QStyleOptionSlider;
class QStyleOptionSpinBox;
class QStyleOptionTab;
class QStyleOptionTabWidgetFrame;
class QStyleOptionToolButton;
class QStyleOptionViewItem;
class QToolButton;
class QWidget;

namespace uwf::ui::detail {

struct ScrollBarIcons {
  const QIcon& up;
  const QIcon& down;
  const QIcon& left;
  const QIcon& right;
};

// Shared style helpers
[[nodiscard]] QColor themeColor(design::Color role);
[[nodiscard]] bool isEnabled(const QStyleOption* option);
[[nodiscard]] QColor textColor(const QStyleOption* option);
void paintRounded(QPainter* painter, const QRectF& rect, const QColor& fill, const QColor& border, qreal radius);
[[nodiscard]] int buttonHorizontalPadding(const QWidget* widget);

// Buttons (DesignStyleButtons.cpp)
void paintButton(const QStyleOption* option, QPainter* painter, const QWidget* widget, const QString& text, const QIcon& glyph, bool tool);
void paintCheckOrRadio(const QStyle& style, QStyle::ControlElement element, const QStyleOptionButton* button, QPainter* painter, const QWidget* widget);
[[nodiscard]] QSize pushButtonSize(const QStyleOptionButton* button, const QWidget* widget);
[[nodiscard]] QSize toolButtonSize(const QStyleOptionToolButton* button, const QWidget* widget);

// Controls (DesignStyleControls.cpp)
[[nodiscard]] bool isLineEditAction(const QToolButton* button, const QLineEdit* edit);
void paintLineEditActionButton(const QStyle& style, QToolButton* button, QLineEdit* edit);
void paintField(const QStyleOption* option, QPainter* painter, const QWidget* widget);
void paintFocusFrame(const QStyleOption* option, QPainter* painter, const QWidget* widget);
void paintTabBarTab(const QStyleOptionTab* tab, QPainter* painter, const QWidget* widget);
[[nodiscard]] QSize tabBarTabSize(const QStyleOptionTab* tab, const QWidget* widget);
void paintComboBoxLabel(const QStyle& style, const QStyleOptionComboBox* combo, QPainter* painter, const QWidget* widget);
void paintProgressBar(QStyle::ControlElement element, const QStyleOptionProgressBar* progress, QPainter* painter, const QWidget* widget);
void paintSpinBox(const QStyle& style, const QStyleOptionComplex* option, QPainter* painter, const QWidget* widget);
void paintScrollBar(const QStyle& style, const QStyleOptionSlider* slider, QPainter* painter, const QWidget* widget, const ScrollBarIcons& icons);
[[nodiscard]] QRect comboBoxSubControlRect(const QStyleOptionComplex* option, QStyle::SubControl sub);
[[nodiscard]] QRect spinBoxSubControlRect(const QStyleOptionComplex* option, QStyle::SubControl sub, const QWidget* widget);
[[nodiscard]] QRect scrollBarSubControlRect(const QStyleOptionSlider* slider, QStyle::SubControl sub, const QWidget* widget);
[[nodiscard]] QRect tabWidgetSubElementRect(QStyle::SubElement element, const QStyleOptionTabWidgetFrame* tabs, const QWidget* widget);

// Views & frames (DesignStyleViews.cpp)
[[nodiscard]] bool isFramelessScrollSurface(const QWidget* widget);
[[nodiscard]] bool wantsStyledScrollBackground(const QWidget* widget);
bool paintShapedFrame(const QStyleOption* option, QPainter* painter, const QWidget* widget);
[[nodiscard]] bool shapedFrameContentsRect(const QStyleOption* option, const QWidget* widget, QRect* out);
void paintItemViewItem(const QStyle& style, const QStyleOption* option, QPainter* painter, const QWidget* widget, bool& fallbackToBase);
void paintItemViewDecorations(const QStyleOption* option, QPainter* painter, const QWidget* widget);
void paintHeaderControl(const QStyle& style, const QStyleOption* option, QPainter* painter, const QWidget* widget);
void paintHeaderEmptyArea(const QStyleOption* option, QPainter* painter);
void paintHeader(QStyle::ControlElement element, const QStyleOptionHeader* header, QPainter* painter, const QWidget* widget);
[[nodiscard]] bool tableItemSubElementRect(QStyle::SubElement element, const QStyleOptionViewItem* item, const QWidget* widget, QRect* out);

}  // namespace uwf::ui::detail
