// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QStyleOptionButton>
#include <QStyleOptionToolButton>
#include <QToolButton>
#include <QtMath>
#include <algorithm>

#include "presentation/design/controls/ControlAnimation.h"
#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/painting/TextPainting.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignStyleInternal.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui::detail {

using design::Color;

namespace {
QMenu* attachedButtonMenu(const QWidget* widget) {
  if (const auto* pushButton = qobject_cast<const QPushButton*>(widget)) return pushButton->menu();
  if (const auto* toolButton = qobject_cast<const QToolButton*>(widget)) {
    if (QMenu* menu = toolButton->menu()) return menu;
    if (const auto* action = toolButton->defaultAction()) return action->menu();
  }
  return nullptr;
}
}  // namespace

int buttonHorizontalPadding(const QWidget* widget) {
  if (buttonRole(widget) == ButtonRole::Link) return 0;
  if (const auto explicitPadding = buttonPaddingX(widget)) return *explicitPadding;
  return widget && widget->maximumHeight() <= 32 ? design::smallButtonPaddingX : design::buttonPaddingX;
}

void paintButton(const QStyleOption* option, QPainter* painter, const QWidget* widget, const QString& text, const QIcon& glyph, const bool tool) {
  painter->save();
  painter->setLayoutDirection(option->direction);
  const auto role = buttonRole(widget);
  const bool link = role == ButtonRole::Link;
  const bool primary = role == ButtonRole::Primary;
  const bool destructive = role == ButtonRole::Destructive;
  const bool close = role == ButtonRole::Close;
  const bool danger = destructive || role == ButtonRole::DangerQuiet || role == ButtonRole::DestructiveSecondary;
  const bool quiet = tool || link || role == ButtonRole::Quiet || role == ButtonRole::DangerQuiet;
  QColor fill = quiet ? QColor(Qt::transparent) : themeColor(Color::Surface);
  QColor ink = danger ? themeColor(Color::Danger) : themeColor(Color::Text);
  QColor border = quiet ? QColor(Qt::transparent) : themeColor(Color::Line);
  QColor hover = themeColor(Color::ButtonHover);
  QColor pressed = themeColor(Color::ButtonPressed);
  const bool mutedLink = link && textTone(widget) == TextTone::Muted;
  if (link) {
    ink = themeColor(mutedLink ? Color::Muted : Color::Accent);
    hover = pressed = Qt::transparent;
  }
  if (danger && !destructive) {
    hover = themeColor(Color::DangerButtonHover);
    pressed = themeColor(Color::DangerButtonPressed);
  }
  if (primary) {
    fill = themeColor(Color::Accent);
    ink = themeColor(Color::AccentText);
    border = Qt::transparent;
    hover = themeColor(Color::AccentHover);
    pressed = themeColor(Color::AccentPressed);
  }
  if (destructive) {
    fill = themeColor(Color::DangerFill);
    ink = Qt::white;
    border = Qt::transparent;
    hover = themeColor(Color::DangerFillHover);
    pressed = themeColor(Color::DangerFillPressed);
  }
  if (close) {
    fill = themeColor(Color::Close);
    border = Qt::transparent;
    ink = themeColor(Color::Muted);
    hover = themeColor(Color::CloseHover);
    pressed = themeColor(Color::ClosePressed);
  }
  const bool checkedIconOnly = isButtonCheckedIconOnly(widget);
  const auto* toolButton = qobject_cast<const QToolButton*>(widget);
  const auto* menu = attachedButtonMenu(widget);
  const bool menuOpen = menu && menu->isVisible();
  const bool hovered = menuOpen || option->state.testFlag(QStyle::State_MouseOver);
  const bool down = (!menuOpen && option->state.testFlag(QStyle::State_Sunken)) || (!checkedIconOnly && option->state.testFlag(QStyle::State_On));
  QColor bottom = !quiet && !primary && !destructive && !close ? DesignSystem::mix(themeColor(Color::Line), themeColor(Color::ButtonEdge), .2) : border;
  qreal pressAmount = 0;
  if (isEnabled(option)) {
    const qreal amount = ControlAnimation::hover(widget, hovered);
    if (mutedLink) ink = DesignSystem::mix(ink, themeColor(Color::Accent), amount);
    fill = DesignSystem::mix(fill, hover, amount);
    pressAmount = !checkedIconOnly && option->state.testFlag(QStyle::State_On) ? 1.0 : ControlAnimation::press(widget, down);
    fill = DesignSystem::mix(fill, pressed, pressAmount);
    if (danger && !destructive) {
      const auto outline = DesignSystem::mix(themeColor(Color::Line), themeColor(Color::Danger), .4);
      const auto emphasis = std::max(amount, pressAmount);
      border = DesignSystem::mix(border, outline, emphasis);
      bottom = DesignSystem::mix(bottom, outline, emphasis);
    }
    if (const qreal closeEmphasis = std::max(amount, pressAmount); close && closeEmphasis > .0) ink = DesignSystem::mix(ink, Qt::white, closeEmphasis);
  } else {
    painter->setOpacity(painter->opacity() * .42);
  }
  const qreal radius = close ? design::closeRadius : design::buttonRadius;
  paintControlShape(*painter, option->rect, radius, fill, border, DesignSystem::mix(bottom, border, pressAmount));
  QFont font = widget ? widget->font() : QApplication::font();
  font.setWeight(link ? QFont::Normal : QFont::Medium);
  font.setUnderline(link && isEnabled(option) && option->state.testFlag(QStyle::State_MouseOver));
  if (tool) font.setPixelSize(design::smallFontSize);
  painter->setFont(font);
  const bool iconOnly = tool && toolButton && toolButton->toolButtonStyle() == Qt::ToolButtonIconOnly;
  const QString label = iconOnly ? QString{} : text;
  const auto* abstractButton = qobject_cast<const QAbstractButton*>(widget);
  const int side = close ? design::closeIconSize : abstractButton ? abstractButton->iconSize().width() : design::iconSize;
  const int iconWidth = glyph.isNull() ? 0 : side;
  const int gap = iconWidth && !label.isEmpty() ? (link ? 5 : design::buttonIconGap) : 0;
  const QIcon trailing = buttonTrailingIcon(widget);
  const int trailingWidth = trailing.isNull() ? 0 : side;
  const int trailingGap = trailingWidth && !label.isEmpty() ? design::buttonIconGap : 0;
  const qreal textWidth = textLineSize(label, font, true).width();
  const qreal total = iconWidth + gap + textWidth + trailingGap + trailingWidth;
  const qreal left = option->rect.left() + (option->rect.width() - total) / 2.0;
  const auto visual = [&](const QRectF& rect) {
    if (option->direction != Qt::RightToLeft) return rect;
    return QRectF(QRectF(option->rect).right() - (rect.right() - option->rect.left()), rect.top(), rect.width(), rect.height());
  };
  auto iconInk = buttonIconColor(widget);
  if (!iconInk.isValid()) iconInk = checkedIconOnly && option->state.testFlag(QStyle::State_On) ? themeColor(Color::Accent) : ink;
  const auto explicitTextColor = buttonTextColor(widget);
  painter->setPen(explicitTextColor.isValid() ? explicitTextColor : ink);
  const auto reference = textVerticalReference(widget);
  const qreal verticalOffset = verticalAlignmentOffset(widget);
  const auto textReference =
      paintTextLine(*painter, visual(QRectF(left + iconWidth + gap, option->rect.top() + verticalOffset, textWidth + 2, option->rect.height())), label, font,
                    Qt::AlignVCenter | Qt::AlignLeading, true, reference);
  const qreal contentCenter = textReference.isEmpty() ? QRectF(option->rect).center().y() + verticalOffset : textReference.center().y();
  if (iconWidth) paintIcon(*painter, glyph, visual(QRectF(left, contentCenter - side / 2.0, side, side)), iconInk);
  if (trailingWidth) paintIcon(*painter, trailing, visual(QRectF(left + total - trailingWidth, contentCenter - side / 2.0, side, side)), ink);
  if (toolButton && menu && toolButton->popupMode() == QToolButton::MenuButtonPopup)
    paintChevronArrow(*painter, visual(QRectF(option->rect.right() - 15, contentCenter - 5, 10, 10)), ink, Qt::DownArrow);
  painter->restore();
}

void paintCheckOrRadio(const QStyle& style, const QStyle::ControlElement element, const QStyleOptionButton* button, QPainter* painter, const QWidget* widget) {
  painter->save();
  painter->setLayoutDirection(button->direction);
  const bool whole = element == QStyle::CE_CheckBox || element == QStyle::CE_RadioButton;
  const bool radio = element == QStyle::CE_RadioButton || element == QStyle::CE_RadioButtonLabel;
  const QRectF contents = whole ? style.subElementRect(radio ? QStyle::SE_RadioButtonContents : QStyle::SE_CheckBoxContents, button, widget) : button->rect;
  QRectF textBounds = contents;
  const bool rtl = button->direction == Qt::RightToLeft;
  const int side = button->icon.isNull() ? 0 : button->iconSize.width();
  if (side) textBounds.adjust(rtl ? 0 : side + 8, 0, rtl ? -side - 8 : 0, 0);
  painter->save();
  if (!isEnabled(button)) painter->setOpacity(painter->opacity() * .5);
  painter->setPen(themeColor(Color::Text));
  const auto textInk = paintTextLine(*painter, textBounds, button->text, widget ? widget->font() : painter->font(), Qt::AlignVCenter | Qt::AlignLeading, true);
  const qreal center = textInk.isEmpty() ? contents.center().y() : textInk.center().y();
  if (side) {
    const qreal left = rtl ? contents.right() - side : contents.left();
    paintIcon(*painter, button->icon, QRectF(left, center - side / 2.0, side, side), themeColor(Color::Muted));
  }
  painter->restore();
  if (whole) {
    QStyleOptionButton indicator(*button);
    indicator.rect = style.subElementRect(radio ? QStyle::SE_RadioButtonIndicator : QStyle::SE_CheckBoxIndicator, button, widget);
    painter->translate(0, center - QRectF(indicator.rect).center().y());
    style.drawPrimitive(radio ? QStyle::PE_IndicatorRadioButton : QStyle::PE_IndicatorCheckBox, &indicator, painter, widget);
  }
  painter->restore();
}

QSize pushButtonSize(const QStyleOptionButton* button, const QWidget* widget) {
  auto typeface = widget ? widget->font() : QApplication::font();
  const bool link = buttonRole(widget) == ButtonRole::Link;
  typeface.setWeight(link ? QFont::Normal : QFont::Medium);
  const bool small = widget && widget->maximumHeight() <= 32;
  const int padding = buttonHorizontalPadding(widget);
  const int glyph = button->icon.isNull() ? 0 : button->iconSize.width();
  const int gap = glyph && !button->text.isEmpty() ? (link ? 5 : design::buttonIconGap) : 0;
  const qreal text = textLineSize(button->text, typeface, true).width();
  const auto trailing = buttonTrailingIcon(widget);
  const int trailingWidth = trailing.isNull() ? 0 : button->iconSize.width() + (text > 0 ? design::buttonIconGap : 0);
  if (link) {
    const int height = typeface.pixelSize() > 0 ? qCeil(typeface.pixelSize() * 1.6) : qCeil(QFontMetricsF(typeface).height() * 1.2);
    return QSize(qCeil(text + glyph + gap + trailingWidth), height);
  }
  return QSize(std::max(small ? 30 : design::buttonHeight, qCeil(text + glyph + gap + trailingWidth + padding * 2 + 2)), small ? 30 : design::buttonHeight);
}

QSize toolButtonSize(const QStyleOptionToolButton* button, const QWidget* widget) {
  auto font = widget ? widget->font() : QApplication::font();
  font.setPixelSize(design::smallFontSize);
  font.setWeight(QFont::Medium);
  const bool iconOnly = button->toolButtonStyle == Qt::ToolButtonIconOnly;
  const qreal text = iconOnly ? 0 : textLineSize(button->text, font, true).width();
  const int glyph = button->icon.isNull() ? 0 : design::iconSize;
  const int gap = glyph && text > 0 ? design::buttonIconGap : 0;
  const int inset = buttonPaddingX(widget).value_or(10);
  return {std::max(32, qCeil(text + glyph + gap + inset * 2 + 2)), 32};
}

}  // namespace uwf::ui::detail
