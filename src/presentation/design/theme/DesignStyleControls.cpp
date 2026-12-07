// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QFocusFrame>
#include <QFontMetricsF>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QRegion>
#include <QStyleOptionComboBox>
#include <QStyleOptionFrame>
#include <QStyleOptionProgressBar>
#include <QStyleOptionSlider>
#include <QStyleOptionSpinBox>
#include <QStyleOptionTab>
#include <QStyleOptionTabWidgetFrame>
#include <QTabBar>
#include <QTabWidget>
#include <QTextLayout>
#include <QToolButton>
#include <algorithm>
#include <utility>

#include "presentation/design/controls/ControlAnimation.h"
#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/painting/BadgePainting.h"
#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/painting/TextPainting.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignStyleInternal.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui::detail {

using design::Color;

namespace {
QRectF lineEditTextInk(const QLineEdit& edit, const QTransform& device) {
  const bool placeholder = edit.displayText().isEmpty();
  QString text = placeholder ? edit.placeholderText() : edit.displayText();
  if (text.isEmpty()) return {};
  const auto metrics = edit.fontMetrics();
  QStyleOptionFrame option;
  option.initFrom(&edit);
  option.rect = edit.contentsRect();
  const auto contents = edit.style()->subElementRect(QStyle::SE_LineEditContents, &option, &edit).marginsRemoved(edit.textMargins());
  int width = contents.width();
  for (auto buttons = edit.findChildren<QToolButton*>(QString(), Qt::FindDirectChildrenOnly); const auto* button : std::as_const(buttons))
    if (isLineEditAction(button, &edit) && button->isVisibleTo(&edit))
      width -= button->width() + edit.style()->pixelMetric(QStyle::PM_LineEditIconMargin, nullptr, &edit);
  // QLineEdit's text rectangle has a two-pixel inset inside its style contents.
  constexpr int nativeTextInset = 2;
  width = std::max(0, width - 2 * nativeTextInset);
  const qreal nativeTop = edit.inputMethodQuery(Qt::ImCursorRectangle).toRectF().top();
  QTextLayout layout(placeholder ? metrics.elidedText(text, Qt::ElideRight, width) : text, edit.font());
  QTextOption textOption;
  textOption.setWrapMode(QTextOption::NoWrap);
  textOption.setTextDirection(placeholder ? (text.isRightToLeft() ? Qt::RightToLeft : Qt::LeftToRight) : edit.layoutDirection());
  textOption.setFlags(QTextOption::IncludeTrailingSpaces);
  layout.setTextOption(textOption);
  layout.beginLayout();
  const auto line = layout.createLine();
  layout.endLayout();
  if (!line.isValid()) return {};
  qreal top = nativeTop;
  if (placeholder) {
    QTextLayout empty(QString{}, edit.font());
    empty.beginLayout();
    const auto emptyLine = empty.createLine();
    empty.endLayout();
    const qreal lineTop = nativeTop + qRound(emptyLine.ascent()) - metrics.ascent();
    const int height = std::max(metrics.height(), metrics.boundingRect(text).height());
    const int flags = static_cast<int>(edit.alignment()) | (text.isRightToLeft() ? Qt::TextForceRightToLeft : Qt::TextForceLeftToRight);
    top = QFontMetricsF(edit.font()).boundingRect(QRectF(0, lineTop, width, height), flags, layout.text()).top();
  }
  return textRasterBounds(layout, QPointF(contents.left() + nativeTextInset, top), edit.rect(), device);
}

QRect tabContentBounds(const QRect& tabRect, const Qt::LayoutDirection direction, const QWidget* widget) {
  const auto kind = tabKind(widget);
  const bool volume = kind == TabKind::Volumes;
  const bool page = kind == TabKind::Pages;
  const bool compact = isTabCompact(widget);
  QRect bounds = tabRect;
  bounds.setWidth(std::max(0, bounds.width() - (page ? 26 : compact && !volume ? 14 : 22)));
  return QStyle::visualRect(direction, tabRect, bounds);
}
}  // namespace

bool isLineEditAction(const QToolButton* button, const QLineEdit* edit) {
  const auto* action = button ? button->defaultAction() : nullptr;
  return edit && action && (action->parent() == edit || edit->actions().contains(action));
}

void paintLineEditActionButton(const QStyle& style, QToolButton* button, QLineEdit* edit) {
  QPainter painter(button);
  auto device = painter.deviceTransform();
  device.translate(-button->x(), -button->y());
  const auto textInk = lineEditTextInk(*edit, device);
  const qreal center = textInk.isEmpty() ? QRectF(button->rect()).center().y() : textInk.center().y() - button->y();
  const int side = style.pixelMetric(QStyle::PM_LineEditIconSize, nullptr, edit);
  const auto opacity = button->property("opacity");
  if (opacity.isValid()) painter.setOpacity(opacity.toReal());
  if (!button->isEnabled()) painter.setOpacity(painter.opacity() * .38);
  const QColor ink = button->isDown() ? themeColor(Color::Text) : themeColor(Color::Muted);
  paintIcon(painter, button->icon(), QRectF((button->width() - side) / 2.0, center - side / 2.0, side, side), ink);
}

void paintField(const QStyleOption* option, QPainter* painter, const QWidget* widget) {
  if (qobject_cast<const QLineEdit*>(widget) &&
      (isPlainPathField(widget) || qobject_cast<const QAbstractSpinBox*>(widget->parentWidget()) || qobject_cast<const QComboBox*>(widget->parentWidget())))
    return;
  painter->save();
  if (!isEnabled(option)) painter->setOpacity(painter->opacity() * .5);
  const bool combo = qobject_cast<const QComboBox*>(widget) != nullptr;
  const bool focused = combo ? isFieldExpanded(widget) : option->state.testFlag(QStyle::State_HasFocus) || (widget && widget->hasFocus());
  QColor fill = themeColor(isEnabled(option) ? Color::Surface : Color::SurfaceSoft);
  if (combo && isEnabled(option)) {
    const bool expanded = isFieldExpanded(widget);
    fill = DesignSystem::mix(fill, themeColor(Color::Hover), ControlAnimation::hover(widget, expanded || option->state.testFlag(QStyle::State_MouseOver)));
    fill = DesignSystem::mix(fill, themeColor(Color::Pressed), ControlAnimation::press(widget, !expanded && option->state.testFlag(QStyle::State_Sunken)));
  }
  paintControlShape(*painter, option->rect, design::fieldRadius, fill, themeColor(Color::Line), themeColor(focused ? Color::Accent : Color::Faint));
  if (focused) {
    QPainterPath clip;
    clip.addRoundedRect(QRectF(option->rect), design::fieldRadius, design::fieldRadius);
    painter->setClipPath(clip, Qt::IntersectClip);
    painter->fillRect(QRectF(option->rect.left(), option->rect.top() + option->rect.height() - 2, option->rect.width(), 2), themeColor(Color::Accent));
  }
  painter->restore();
}

void paintFocusFrame(const QStyleOption* option, QPainter* painter, const QWidget* widget) {
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing);
  painter->setPen(QPen(themeColor(Color::Accent), 2));
  painter->setBrush(Qt::NoBrush);
  const auto* frame = qobject_cast<const QFocusFrame*>(widget);
  const auto* target = frame ? frame->widget() : nullptr;
  if (const auto* tabBar = qobject_cast<const QTabBar*>(target)) {
    const int current = tabBar->currentIndex();
    const QRect tabRect = current >= 0 ? tabBar->tabRect(current) : QRect{};
    const QRect contentBounds = tabRect.isValid() ? tabContentBounds(tabRect, tabBar->layoutDirection(), tabBar) : QRect{};
    if (!contentBounds.isEmpty()) {
      QRegion buttonRegion;
      for (const auto buttons = tabBar->findChildren<const QToolButton*>(QString(), Qt::FindDirectChildrenOnly); const auto* button : buttons)
        if (button->isVisibleTo(tabBar)) buttonRegion |= button->geometry();
      const QRegion visibleTabs = QRegion(tabBar->rect()) - buttonRegion;
      if (visibleTabs.intersects(contentBounds)) {
        const int margin = design::focusWidth + design::focusOffset;
        QRectF clip = QRectF(option->rect).adjusted(1, 1, -1, -1);
        const auto* tabWidget = qobject_cast<const QTabWidget*>(tabBar->parentWidget());
        const bool clippedLeft = contentBounds.left() < tabBar->rect().left() || (tabWidget && tabBar->geometry().left() > tabWidget->rect().left());
        const bool clippedRight = contentBounds.right() > tabBar->rect().right() || (tabWidget && tabBar->geometry().right() < tabWidget->rect().right());
        if (clippedLeft) clip.setLeft(std::max(clip.left(), static_cast<qreal>(margin)));
        if (clippedRight) clip.setRight(std::min(clip.right(), static_cast<qreal>(tabBar->width() + margin)));
        if (clip.width() > 0 && clip.height() > 0) {
          QRegion paintClip(clip.toAlignedRect());
          if (!buttonRegion.isEmpty()) {
            QRegion excludedButtons;
            for (const QRect& rect : buttonRegion) {
              const QRect translated = rect.translated(margin, margin);
              excludedButtons |= QRect(translated.left(), option->rect.top(), translated.width(), option->rect.height());
            }
            paintClip -= excludedButtons;
          }
          painter->setClipRegion(paintClip, Qt::IntersectClip);
          const QRectF ring = QRectF(contentBounds.translated(margin, margin)).adjusted(-3, -1, 3, -5).intersected(QRectF(option->rect).adjusted(1, 1, -1, -1));
          if (ring.width() > 2 && ring.height() > 2) painter->drawRoundedRect(ring, design::buttonRadius, design::buttonRadius);
        }
      }
    }
    painter->restore();
    return;
  }
  const auto role = buttonRole(target);
  const qreal radius = qobject_cast<const QComboBox*>(target) || qobject_cast<const QLineEdit*>(target) || qobject_cast<const QAbstractSpinBox*>(target)
                           ? design::fieldRadius
                       : role == ButtonRole::Close ? design::closeRadius
                       : role == ButtonRole::Link  ? 0
                                                   : design::buttonRadius;
  const qreal baseRadius = focusRadius(target).value_or(radius);
  const qreal outlineRadius = baseRadius > 0 ? baseRadius + design::focusOffset + design::focusWidth / 2.0 : 0;
  painter->drawRoundedRect(QRectF(option->rect).adjusted(1, 1, -1, -1), outlineRadius, outlineRadius);
  painter->restore();
}

void paintTabBarTab(const QStyleOptionTab* tab, QPainter* painter, const QWidget* widget) {
  painter->save();
  painter->setLayoutDirection(tab->direction);
  if (!isEnabled(tab)) painter->setOpacity(painter->opacity() * .42);
  const auto kind = tabKind(widget);
  const bool volume = kind == TabKind::Volumes;
  const bool page = kind == TabKind::Pages;
  const bool compact = isTabCompact(widget);
  const QRect bounds = tabContentBounds(tab->rect, tab->direction, widget);
  const auto visual = [&](const QRectF& logical) {
    return tab->direction == Qt::RightToLeft ? QRectF(bounds.right() + bounds.left() + 1 - logical.right(), logical.top(), logical.width(), logical.height())
                                             : logical;
  };
  const bool selected = tab->state.testFlag(QStyle::State_Selected);
  if (selected) {
    painter->setPen(Qt::NoPen);
    painter->setBrush(themeColor(Color::Accent));
    painter->drawRoundedRect(QRectF(bounds.left(), bounds.bottom() - 2, bounds.width(), 3), 2, 2);
  }
  QFont font = widget ? widget->font() : QApplication::font();
  font.setPixelSize(volume || compact ? 12 : 13);
  font.setWeight(selected ? QFont::DemiBold : QFont::Normal);
  painter->setFont(font);
  const QColor ink = themeColor(selected ? Color::Text : Color::Muted);
  int x = bounds.left() + (volume ? 4 : 0);
  if (!tab->icon.isNull()) {
    const int accent = accentTab(widget);
    const QColor iconColor = volume && accent >= 0 && accent == tab->tabIndex ? themeColor(Color::Accent) : ink;
    paintIcon(*painter, tab->icon, visual(QRectF(x, QRectF(bounds).center().y() - 8 - (volume ? 0 : page ? 6.5 : 3), 16, 16)), iconColor);
    x += 23;
  }
  painter->setPen(ink);
  const auto decoration = tabDecoration(widget, tab->tabIndex);
  const int copyHeight = bounds.height() - (volume ? 0 : page ? 13 : 6);
  const qreal textWidth = textLineSize(tab->text, font, true).width();
  paintTextLine(*painter, visual(QRectF(x, bounds.top(), textWidth + 2, copyHeight)), tab->text, font, Qt::AlignVCenter | Qt::AlignLeading, true);
  qreal trailingX = x + textWidth;
  if (!decoration.indicatorIcon.isEmpty()) {
    trailingX += 6;
    paintIcon(*painter, cachedResourceIcon(decoration.indicatorIcon), visual(QRectF(trailingX, bounds.top() + (copyHeight - 14) / 2.0, 14, 14)),
              themeColor(Color::Warning));
    trailingX += 14;
  }
  if (decoration.count >= 0) {
    QFont badgeFont = font;
    badgeFont.setPixelSize(11);
    badgeFont.setWeight(QFont::Normal);
    const QString caption = QString::number(decoration.count);
    const auto badgeSize = countBadgeSize(caption, badgeFont);
    trailingX += 6;
    const QRectF badge(trailingX, bounds.top() + (copyHeight - badgeSize.height()) / 2.0, badgeSize.width(), badgeSize.height());
    paintCountBadge(*painter, visual(badge), caption, badgeFont);
  }
  painter->restore();
}

QSize tabBarTabSize(const QStyleOptionTab* tab, const QWidget* widget) {
  const auto kind = tabKind(widget);
  const bool volume = kind == TabKind::Volumes;
  const bool page = kind == TabKind::Pages;
  const bool compact = isTabCompact(widget);
  QFont font = widget ? widget->font() : QApplication::font();
  font.setPixelSize(volume || compact ? 12 : 13);
  font.setWeight(QFont::DemiBold);
  const auto decoration = tabDecoration(widget, tab->tabIndex);
  auto badgeFont = font;
  badgeFont.setPixelSize(11);
  badgeFont.setWeight(QFont::Normal);
  const int badge = decoration.count >= 0 ? countBadgeSize(QString::number(decoration.count), badgeFont).width() + 6 : 0;
  const bool indicator = !decoration.indicatorIcon.isEmpty();
  return QSize(QFontMetrics(font).horizontalAdvance(tab->text) + (tab->icon.isNull() ? 0 : 23) + (volume ? 8 : 0) +
                   (page                 ? 26
                    : compact && !volume ? 14
                                         : 22) +
                   badge + (indicator ? 20 : 0),
               volume ? (compact ? 38 : 47)
               : page ? 35
                      : 42);
}

void paintComboBoxLabel(const QStyle& style, const QStyleOptionComboBox* combo, QPainter* painter, const QWidget* widget) {
  if (combo->editable) return;
  painter->save();
  painter->setLayoutDirection(combo->direction);
  painter->setPen(textColor(combo));
  paintTextLine(*painter, style.subControlRect(QStyle::CC_ComboBox, combo, QStyle::SC_ComboBoxEditField, widget), combo->currentText,
                widget ? widget->font() : painter->font());
  painter->restore();
}

void paintProgressBar(const QStyle::ControlElement element, const QStyleOptionProgressBar* progress, QPainter* painter, const QWidget* widget) {
  painter->save();
  const bool enabled = isEnabled(progress);
  if (!enabled) painter->setOpacity(painter->opacity() * .42);
  const QRectF track(progress->rect.left(), QRectF(progress->rect).center().y() - 2, progress->rect.width(), 4);
  if (element != QStyle::CE_ProgressBarContents) paintRounded(painter, track, themeColor(Color::Line), Qt::transparent, 2);
  if (element == QStyle::CE_ProgressBarGroove) {
    painter->restore();
    return;
  }
  qreal fraction = 0;
  const auto* progressBar = qobject_cast<const QProgressBar*>(widget);
  if (progress->maximum > progress->minimum) {
    const qreal value = progressBar ? ControlAnimation::progressValue(progressBar) : progress->progress;
    const qreal span = static_cast<qreal>(progress->maximum) - static_cast<qreal>(progress->minimum);
    fraction = (value - static_cast<qreal>(progress->minimum)) / span;
  }
  const bool busy = progress->minimum == 0 && progress->maximum == 0;
  if (busy) fraction = .38;
  fraction = std::clamp(fraction, 0.0, 1.0);
  const bool inverted = (progress->direction == Qt::RightToLeft) != progress->invertedAppearance;
  QRectF fill = track;
  fill.setWidth(track.width() * fraction);
  if (busy) {
    painter->setClipRect(track, Qt::IntersectClip);
    if (enabled && DesignSystem::instance().animationsEnabled() && progressBar) {
      const qreal phase = ControlAnimation::busyPhase(progressBar);
      const qreal travel = track.width() * .38 * (-1.1 + 4.8 * phase);
      if (inverted)
        fill.moveRight(track.right() - travel);
      else
        fill.moveLeft(track.left() + travel);
    } else {
      fill.moveCenter(track.center());
    }
  } else if (inverted) {
    fill.moveRight(track.right());
  }
  const auto ink = progressColor(widget);
  paintRounded(painter, fill, ink.isValid() ? ink : themeColor(Color::Accent), Qt::transparent, 2);
  painter->restore();
}

void paintSpinBox(const QStyle& style, const QStyleOptionComplex* option, QPainter* painter, const QWidget* widget) {
  paintField(option, painter, widget);
  if (widget) {
    const auto unit = spinBoxUnit(widget);
    if (!unit.isEmpty() && !isSpinBoxUnitChild(widget)) {
      painter->save();
      painter->setLayoutDirection(Qt::LeftToRight);
      QFont type = widget->font();
      type.setPixelSize(11);
      painter->setFont(type);
      painter->setPen(themeColor(Color::Muted));
      if (!isEnabled(option)) painter->setOpacity(painter->opacity() * .5);
      const Qt::Alignment unitAlignment = (option->direction == Qt::RightToLeft ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter | Qt::AlignAbsolute;
      paintTextLine(*painter, option->rect.adjusted(8, 1, -8, -1), unit, painter->font(), unitAlignment);
      painter->restore();
    }
  }
  if (const auto* spin = qstyleoption_cast<const QStyleOptionSpinBox*>(option); spin && spin->buttonSymbols != QAbstractSpinBox::NoButtons) {
    paintChevronArrow(*painter, style.subControlRect(QStyle::CC_SpinBox, option, QStyle::SC_SpinBoxUp, widget), textColor(option), Qt::UpArrow);
    paintChevronArrow(*painter, style.subControlRect(QStyle::CC_SpinBox, option, QStyle::SC_SpinBoxDown, widget), textColor(option), Qt::DownArrow);
  }
}

void paintScrollBar(const QStyle& style, const QStyleOptionSlider* slider, QPainter* painter, const QWidget* widget, const ScrollBarIcons& icons) {
  const bool thin = isThinScrollBar(widget);
  const bool vertical = slider->orientation == Qt::Vertical;
  const bool rtlHorizontal = !vertical && slider->direction == Qt::RightToLeft;
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing);
  // The non-opaque scrollbar lets QWidget restore its parent's pixels before
  // each paint. Drawing only the thumb/buttons preserves both Mica and the
  // opaque background of text editors, without leaving old thumb pixels.
  const auto active = slider->activeSubControls;
  const bool hovered = slider->state.testFlag(QStyle::State_MouseOver);
  const bool pressed = slider->state.testFlag(QStyle::State_Sunken);
  const QColor resting = themeColor(Color::ScrollbarThumb);
  QColor thumbColor = resting;
  if ((hovered || pressed) && active.testFlag(QStyle::SC_ScrollBarSlider)) thumbColor = themeColor(Color::ScrollbarThumbHover);
  const auto sliderRect = style.subControlRect(QStyle::CC_ScrollBar, slider, QStyle::SC_ScrollBarSlider, widget);
  const auto inset = design::fullScrollBarThumbInset;
  const QRectF thumb = thin       ? QRectF(sliderRect).adjusted(2, 2, -2, -2)
                       : vertical ? QRectF(sliderRect).adjusted(inset, 0, -inset, 0)
                                  : QRectF(sliderRect).adjusted(0, inset, 0, -inset);
  paintRounded(painter, thumb, thin ? themeColor(Color::Faint) : thumbColor, Qt::transparent, thin ? 3 : (design::fullScrollBarWidth - 2 * inset) / 2.0);
  if (!thin) {
    for (const auto sub : {QStyle::SC_ScrollBarSubLine, QStyle::SC_ScrollBarAddLine}) {
      const QRect button = style.subControlRect(QStyle::CC_ScrollBar, slider, sub, widget);
      if (button.isEmpty()) continue;
      const bool buttonPressed = pressed && active.testFlag(sub);
      const bool buttonHovered = hovered && active.testFlag(sub);
      const auto center = QRectF(button).center();
      const QColor arrowInk = buttonHovered || buttonPressed ? themeColor(Color::ScrollbarThumbHover) : resting;
      // SVG assets define scrollbar glyphs independently of installed symbol fonts.
      const bool subLine = sub == QStyle::SC_ScrollBarSubLine;
      const auto& glyph = vertical ? (subLine ? icons.up : icons.down) : ((subLine != rtlHorizontal) ? icons.left : icons.right);
      const qreal side = buttonPressed ? design::fullScrollBarPressedArrowSize : design::fullScrollBarArrowSize;
      paintIcon(*painter, glyph, QRectF(center.x() - side / 2, center.y() - side / 2, side, side), arrowInk);
    }
  }
  painter->restore();
}

QRect comboBoxSubControlRect(const QStyleOptionComplex* option, const QStyle::SubControl sub) {
  const QRect r = option->rect;
  if (sub == QStyle::SC_ComboBoxArrow) return QStyle::visualRect(option->direction, r, QRect(r.right() - 27, r.top(), 24, r.height()));
  if (sub == QStyle::SC_ComboBoxEditField) return QStyle::visualRect(option->direction, r, r.adjusted(10, 1, -30, -1));
  if (sub == QStyle::SC_ComboBoxFrame) return r;
  return {};
}

QRect spinBoxSubControlRect(const QStyleOptionComplex* option, const QStyle::SubControl sub, const QWidget* widget) {
  const QRect r = option->rect;
  const auto* spin = qstyleoption_cast<const QStyleOptionSpinBox*>(option);
  const bool buttons = spin && spin->buttonSymbols != QAbstractSpinBox::NoButtons;
  if (sub == QStyle::SC_SpinBoxEditField) {
    const auto unit = spinBoxUnit(widget);
    int reserve = 0;
    if (!unit.isEmpty()) {
      QFont unitFont = widget ? widget->font() : QApplication::font();
      unitFont.setPixelSize(11);
      reserve = QFontMetrics(unitFont).horizontalAdvance(unit) + 10;
    }
    return QStyle::visualRect(option->direction, r, r.adjusted(10, 1, -std::max(buttons ? 20 : 8, reserve + 8), -1));
  }
  if (sub == QStyle::SC_SpinBoxFrame) return r;
  const int innerHeight = std::max(0, r.height() - 2);
  const int upHeight = innerHeight / 2;
  const int downHeight = innerHeight - upHeight;
  if (sub == QStyle::SC_SpinBoxUp) return buttons ? QStyle::visualRect(option->direction, r, QRect(r.right() - 18, r.top() + 1, 17, upHeight)) : QRect{};
  if (sub == QStyle::SC_SpinBoxDown)
    return buttons ? QStyle::visualRect(option->direction, r, QRect(r.right() - 18, r.top() + 1 + upHeight, 17, downHeight)) : QRect{};
  return {};
}

QRect scrollBarSubControlRect(const QStyleOptionSlider* slider, const QStyle::SubControl sub, const QWidget* widget) {
  const QRect r = slider->rect;
  const bool vertical = slider->orientation == Qt::Vertical;
  const bool thin = isThinScrollBar(widget);
  const int length = std::max(0, vertical ? r.height() : r.width());
  const int button = thin ? 0 : std::min(design::fullScrollBarButtonExtent, length / 2);
  const int groove = std::max(0, length - button * 2);
  const qint64 range = static_cast<qint64>(slider->maximum) - slider->minimum;
  const qint64 pageStep = std::max<qint64>(0, slider->pageStep);
  const int thumb = range <= 0 ? groove
                               : std::clamp(static_cast<int>(static_cast<qint64>(groove) * pageStep / (range + pageStep)),
                                            std::min(thin ? 24 : design::fullScrollBarMinimumThumb, groove), groove);
  const int position =
      QStyle::sliderPositionFromValue(slider->minimum, slider->maximum, slider->sliderPosition, std::max(0, groove - thumb), slider->upsideDown);
  const auto section = [&](const int offset, const int extent) {
    const QRect logical = vertical ? QRect(r.left(), r.top() + offset, r.width(), extent) : QRect(r.left() + offset, r.top(), extent, r.height());
    return vertical ? logical : QStyle::visualRect(slider->direction, r, logical);
  };
  if (sub == QStyle::SC_ScrollBarGroove) return section(button, groove);
  if (sub == QStyle::SC_ScrollBarSubLine) return section(0, button);
  if (sub == QStyle::SC_ScrollBarAddLine) return section(length - button, button);
  if (sub == QStyle::SC_ScrollBarSlider) return section(button + position, thumb);
  if (sub == QStyle::SC_ScrollBarSubPage) return section(button, position);
  if (sub == QStyle::SC_ScrollBarAddPage) return section(button + position + thumb, groove - position - thumb);
  return {};
}

QRect tabWidgetSubElementRect(const QStyle::SubElement element, const QStyleOptionTabWidgetFrame* tabs, const QWidget* widget) {
  const int height = tabs->tabBarSize.height();
  const auto* tabWidget = qobject_cast<const QTabWidget*>(widget);
  const auto visibleCornerWidth = [&](const Qt::Corner cornerSide, const int optionWidth) {
    const auto* corner = tabWidget ? tabWidget->cornerWidget(cornerSide) : nullptr;
    const int minWidth = corner && corner->isVisibleTo(tabWidget) ? corner->minimumWidth() : 0;
    return std::max(optionWidth, minWidth);
  };
  const int leftCornerWidth = visibleCornerWidth(Qt::TopLeftCorner, tabs->leftCornerWidgetSize.width());
  const int rightCornerWidth = visibleCornerWidth(Qt::TopRightCorner, tabs->rightCornerWidgetSize.width());
  const QRect r = tabs->rect;
  if (element == QStyle::SE_TabWidgetTabPane || element == QStyle::SE_TabWidgetTabContents) return r.adjusted(0, height, 0, 0);
  if (element == QStyle::SE_TabWidgetLeftCorner) return QStyle::visualRect(tabs->direction, r, QRect(r.left(), r.top(), leftCornerWidth, height));
  if (element == QStyle::SE_TabWidgetTabBar)
    return QStyle::visualRect(tabs->direction, r,
                              QRect(r.left() + leftCornerWidth, r.top(), std::max(0, r.width() - leftCornerWidth - rightCornerWidth), height));
  if (element == QStyle::SE_TabWidgetRightCorner)
    return QStyle::visualRect(tabs->direction, r, QRect(r.right() - rightCornerWidth + 1, r.top(), rightCornerWidth, height));
  return {};
}

}  // namespace uwf::ui::detail
