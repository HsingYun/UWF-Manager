// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/design/theme/DesignStyle.h"

#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QDialog>
#include <QEvent>
#include <QFocusFrame>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTabBar>
#include <QToolButton>
#include <QtMath>
#include <algorithm>
#include <cstdint>

#include "presentation/design/controls/ControlAnimation.h"
#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/controls/FocusIndicator.h"
#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/painting/MenuPainting.h"
#include "presentation/design/painting/TextPainting.h"
#include "presentation/design/surfaces/PopupAppearance.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignStyleInternal.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace detail {
using design::Color;

QColor themeColor(const Color role) { return DesignSystem::instance().color(role); }
bool isEnabled(const QStyleOption* option) { return option->state.testFlag(QStyle::State_Enabled); }
QColor textColor(const QStyleOption* option) {
  return isEnabled(option) ? themeColor(Color::Text) : DesignSystem::mix(themeColor(Color::Text), themeColor(Color::Surface), .58);
}
void paintRounded(QPainter* painter, const QRectF& rect, const QColor& fill, const QColor& border, const qreal radius) {
  paintControlShape(*painter, rect, radius, fill, border);
}
}  // namespace detail

using design::Color;

DesignStyle::DesignStyle() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) { FocusIndicator::install(); }

void DesignStyle::polish(QWidget* widget) {
  QProxyStyle::polish(widget);
  if (!widget) return;
  bool lineEditAction = false;
  if (auto* button = qobject_cast<QToolButton*>(widget)) {
    if (const auto* edit = qobject_cast<QLineEdit*>(button->parentWidget()); detail::isLineEditAction(button, edit)) {
      lineEditAction = true;
      widget->installEventFilter(this);
    }
  }
  if (auto* area = qobject_cast<QAbstractScrollArea*>(widget)) syncScrollAreaSurface(area);
  if (auto* edit = qobject_cast<QLineEdit*>(widget); edit && isPlainPathField(edit)) setPlainPathField(edit, true);
  if (auto* label = qobject_cast<QLabel*>(widget); label && label->metaObject() == &QLabel::staticMetaObject) {
    if (const auto tone = textTone(label); tone != TextTone::Default) setTextTone(label, tone);
  }
  if (qobject_cast<QDialog*>(widget) && isDialogSurface(widget)) widget->setAutoFillBackground(false);
  if (auto* header = qobject_cast<QHeaderView*>(widget)) header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  if (!lineEditAction &&
      (qobject_cast<QPushButton*>(widget) || qobject_cast<QToolButton*>(widget) || qobject_cast<QComboBox*>(widget) || qobject_cast<QProgressBar*>(widget)))
    ControlAnimation::attach(widget);
  if (qobject_cast<QScrollBar*>(widget)) {
    widget->setAttribute(Qt::WA_OpaquePaintEvent, false);
    widget->setAttribute(Qt::WA_Hover);
    widget->setAutoFillBackground(false);
  }
  if (qobject_cast<QMenu*>(widget)) {
    configurePopupAppearance(widget);
    if (!widget->testAttribute(Qt::WA_SetFont)) {
      QFont font;
      font.setPixelSize(design::smallFontSize);
      widget->setFont(font);
    }
    widget->setAttribute(Qt::WA_Hover);
  }
}

void DesignStyle::unpolish(QWidget* widget) {
  if (widget) widget->removeEventFilter(this);
  QProxyStyle::unpolish(widget);
}

void DesignStyle::polish(QPalette& palette) { palette = DesignSystem::instance().palette(); }

bool DesignStyle::eventFilter(QObject* object, QEvent* event) {
  auto* button = qobject_cast<QToolButton*>(object);
  auto* edit = button ? qobject_cast<QLineEdit*>(button->parentWidget()) : nullptr;
  if (event->type() == QEvent::Paint && detail::isLineEditAction(button, edit)) {
    detail::paintLineEditActionButton(*this, button, edit);
    return true;
  }
  return QProxyStyle::eventFilter(object, event);
}

void DesignStyle::drawPrimitive(const PrimitiveElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget) const {
  painter->save();
  switch (element) {
    case PE_PanelButtonCommand:
    case PE_PanelButtonTool:
    case PE_FrameDefaultButton:
      painter->restore();
      return;
    case PE_PanelLineEdit:
      detail::paintField(option, painter, widget);
      painter->restore();
      return;
    case PE_Widget:
      if (detail::wantsStyledScrollBackground(widget)) {
        painter->fillRect(option->rect, option->palette.brush(widget->backgroundRole()));
        painter->restore();
        return;
      }
      break;
    case PE_Frame:
      if (detail::isFramelessScrollSurface(widget)) {
        painter->restore();
        return;
      }
      break;
    case PE_FrameMenu:
    case PE_FrameLineEdit:
      painter->restore();
      return;
    case PE_PanelScrollAreaCorner:
      // Preserve the scrolling surface underneath the intersection, including
      // the alpha backing of Mica dialogs. A separate fill creates a rectangle.
      painter->restore();
      return;
    case PE_PanelMenu:
      if (widget && widget->testAttribute(Qt::WA_TranslucentBackground)) {
        painter->setCompositionMode(QPainter::CompositionMode_Source);
        painter->fillRect(option->rect, Qt::transparent);
        painter->setCompositionMode(QPainter::CompositionMode_SourceOver);
      }
      paintPopupSurface(*painter, option->rect);
      painter->restore();
      return;
    case PE_PanelTipLabel:
      detail::paintRounded(painter, option->rect, detail::themeColor(Color::Surface), detail::themeColor(Color::Line), 4);
      painter->restore();
      return;
    case PE_FrameFocusRect:
      if (qobject_cast<const QFocusFrame*>(widget)) drawControl(CE_FocusFrame, option, painter, widget);
      painter->restore();
      return;
    case PE_IndicatorCheckBox:
    case PE_IndicatorItemViewItemCheck: {
      if (!detail::isEnabled(option)) painter->setOpacity(painter->opacity() * .42);
      const bool on = option->state.testFlag(State_On) || option->state.testFlag(State_NoChange);
      const QRect box(option->rect.center().x() - 7, option->rect.center().y() - 7, 15, 15);
      detail::paintRounded(painter, box, detail::themeColor(on ? Color::Accent : Color::Surface), detail::themeColor(on ? Color::Accent : Color::Faint), 3);
      if (option->state.testFlag(State_NoChange)) {
        painter->setPen(QPen(detail::themeColor(Color::AccentText), 1.8));
        painter->drawLine(box.center() + QPoint(-3, 0), box.center() + QPoint(3, 0));
      } else if (on) {
        paintCheckMark(*painter, box, detail::themeColor(Color::AccentText));
      }
      painter->restore();
      return;
    }
    case PE_IndicatorRadioButton: {
      if (!detail::isEnabled(option)) painter->setOpacity(painter->opacity() * .42);
      const bool on = option->state.testFlag(State_On);
      painter->setRenderHint(QPainter::Antialiasing);
      painter->setPen(QPen(detail::themeColor(on ? Color::Accent : Color::Faint), 1));
      painter->setBrush(detail::themeColor(on ? Color::Accent : Color::Surface));
      painter->drawEllipse(QRectF(option->rect).adjusted(.5, .5, -.5, -.5));
      if (on) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(detail::themeColor(Color::AccentText));
        painter->drawEllipse(QRectF(QRectF(option->rect).center() - QPointF(3, 3), QSizeF(6, 6)));
      }
      painter->restore();
      return;
    }
    case PE_IndicatorArrowDown:
    case PE_IndicatorArrowUp:
    case PE_IndicatorArrowLeft:
    case PE_IndicatorArrowRight:
      paintChevronArrow(*painter, option->rect, detail::textColor(option),
                        element == PE_IndicatorArrowDown   ? Qt::DownArrow
                        : element == PE_IndicatorArrowUp   ? Qt::UpArrow
                        : element == PE_IndicatorArrowLeft ? Qt::LeftArrow
                                                           : Qt::RightArrow);
      painter->restore();
      return;
    case PE_IndicatorBranch:
      if (option->state.testFlag(State_Children))
        paintChevronArrow(*painter, option->rect, detail::themeColor(Color::Muted),
                          option->state.testFlag(State_Open)     ? Qt::DownArrow
                          : option->direction == Qt::RightToLeft ? Qt::LeftArrow
                                                                 : Qt::RightArrow);
      painter->restore();
      return;
    case PE_FrameTabWidget:
    case PE_FrameTabBarBase:
    case PE_IndicatorToolBarHandle:
    case PE_IndicatorToolBarSeparator:
      painter->restore();
      return;
    case PE_PanelItemViewItem: {
      const bool selected = option->state.testFlag(State_Selected);
      const bool hovered = option->state.testFlag(State_MouseOver);
      if (selected || hovered) painter->fillRect(option->rect, detail::themeColor(selected ? Color::Selected : Color::Hover));
      painter->restore();
      return;
    }
    default:
      break;
  }
  painter->restore();
  QProxyStyle::drawPrimitive(element, option, painter, widget);
}

void DesignStyle::drawControl(const ControlElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget) const {
  if (element == CE_ToolBar || element == CE_Splitter) {
    painter->fillRect(option->rect, detail::themeColor(element == CE_ToolBar ? Color::Surface : Color::Line));
    return;
  }
  if (element == CE_ShapedFrame && detail::paintShapedFrame(option, painter, widget)) return;
  if (element == CE_CheckBox || element == CE_RadioButton || element == CE_CheckBoxLabel || element == CE_RadioButtonLabel) {
    if (const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option)) {
      detail::paintCheckOrRadio(*this, element, button, painter, widget);
      return;
    }
  }
  if (element == CE_MenuEmptyArea) return;
  if (element == CE_FocusFrame) {
    detail::paintFocusFrame(option, painter, widget);
    return;
  }
  if (element == CE_ItemViewItem) {
    bool fallback = false;
    detail::paintItemViewItem(*this, option, painter, widget, fallback);
    if (fallback) QProxyStyle::drawControl(element, option, painter, widget);
    detail::paintItemViewDecorations(option, painter, widget);
    return;
  }
  if (element == CE_PushButton) {
    if (const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option)) {
      detail::paintButton(option, painter, widget, button->text, button->icon, false);
      return;
    }
  }
  if (element == CE_ToolButtonLabel) {
    if (const auto* button = qstyleoption_cast<const QStyleOptionToolButton*>(option)) {
      detail::paintButton(option, painter, widget, button->text, button->icon, true);
      return;
    }
  }
  if (element == CE_Header) {
    detail::paintHeaderControl(*proxy(), option, painter, widget);
    return;
  }
  if (element == CE_HeaderEmptyArea) {
    detail::paintHeaderEmptyArea(option, painter);
    return;
  }
  if (element == CE_HeaderSection || element == CE_HeaderLabel) {
    if (const auto* header = qstyleoption_cast<const QStyleOptionHeader*>(option)) {
      detail::paintHeader(element, header, painter, widget);
      return;
    }
  }
  if (element == CE_MenuItem) {
    if (const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option)) {
      const auto* menu = qobject_cast<const QMenu*>(widget);
      const auto* action = menu ? menu->actionAt(item->rect.center()) : nullptr;
      MenuItemPaintSpec spec;
      spec.rect = item->rect;
      spec.direction = item->direction;
      spec.font = item->font;
      spec.text = item->text;
      spec.icon = item->icon;
      spec.itemType = item->menuItemType;
      spec.checkType = item->checkType;
      spec.enabled = detail::isEnabled(item);
      spec.selected = item->state.testFlag(State_Selected);
      spec.checked = item->checked;
      spec.heading = isMenuHeading(action);
      spec.destructive = actionRole(action) == ButtonRole::Destructive;
      spec.highlightKey = action ? static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(action))
                                 : (static_cast<std::uint64_t>(static_cast<std::uint32_t>(item->rect.y())) << 32) | static_cast<std::uint32_t>(item->rect.x());
      paintMenuItem(*painter, widget, spec);
      return;
    }
  }
  if (element == CE_TabBarTab) {
    if (const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option)) {
      detail::paintTabBarTab(tab, painter, widget);
      return;
    }
  }
  if (element == CE_ComboBoxLabel) {
    if (const auto* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option)) {
      detail::paintComboBoxLabel(*this, combo, painter, widget);
      return;
    }
  }
  if (element == CE_ProgressBarLabel) return;
  if (element == CE_ProgressBar || element == CE_ProgressBarGroove || element == CE_ProgressBarContents) {
    if (const auto* progress = qstyleoption_cast<const QStyleOptionProgressBar*>(option)) {
      detail::paintProgressBar(element, progress, painter, widget);
      return;
    }
  }
  QProxyStyle::drawControl(element, option, painter, widget);
}

void DesignStyle::drawComplexControl(const ComplexControl control, const QStyleOptionComplex* option, QPainter* painter, const QWidget* widget) const {
  if (control == CC_ToolButton) {
    if (const auto* button = qstyleoption_cast<const QStyleOptionToolButton*>(option)) {
      detail::paintButton(option, painter, widget, button->text, button->icon, true);
      return;
    }
  }
  if (control == CC_ComboBox) {
    detail::paintField(option, painter, widget);
    const QColor arrowColor = detail::isEnabled(option) ? detail::themeColor(Color::Muted) : detail::textColor(option);
    paintChevronArrow(*painter, subControlRect(control, option, SC_ComboBoxArrow, widget), arrowColor, Qt::DownArrow);
    return;
  }
  if (control == CC_SpinBox) {
    detail::paintSpinBox(*this, option, painter, widget);
    return;
  }
  if (control == CC_ScrollBar) {
    if (const auto* slider = qstyleoption_cast<const QStyleOptionSlider*>(option)) {
      const detail::ScrollBarIcons icons{m_scrollUp, m_scrollDown, m_scrollLeft, m_scrollRight};
      detail::paintScrollBar(*this, slider, painter, widget, icons);
      return;
    }
  }
  QProxyStyle::drawComplexControl(control, option, painter, widget);
}

QSize DesignStyle::sizeFromContents(const ContentsType type, const QStyleOption* option, const QSize& size, const QWidget* widget) const {
  if (type == CT_PushButton) {
    if (const auto* button = qstyleoption_cast<const QStyleOptionButton*>(option)) return detail::pushButtonSize(button, widget);
  }
  if (type == CT_ToolButton) {
    if (const auto* button = qstyleoption_cast<const QStyleOptionToolButton*>(option)) return detail::toolButtonSize(button, widget);
  }
  if (type == CT_LineEdit && isPlainPathField(widget)) return size;
  if (type == CT_LineEdit || type == CT_ComboBox || type == CT_SpinBox)
    return QSize(size.width() + design::fieldPaddingX * 2 + (type == CT_LineEdit ? 0 : 24), std::max(design::fieldHeight, size.height() + 12));
  if (type == CT_MenuItem) {
    if (const auto* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option)) {
      if (item->menuItemType == QStyleOptionMenuItem::Separator) return QSize(10, 9);
      const auto label = item->text.section(u'\t', 0, 0);
      const int hidden = qCeil(textLineSize(label, item->font, true).width() - textLineSize(menuItemDisplayLabel(label), item->font, true).width());
      // QMenu adds shortcut width after this call; the minimum belongs to the popup itself.
      const int padding = 20 + (!item->icon.isNull() ? 26 : 0) + (item->checkType != QStyleOptionMenuItem::NotCheckable ? 26 : 0) +
                          (item->menuItemType == QStyleOptionMenuItem::SubMenu ? 26 : 0) +
                          (item->reservedShortcutWidth > 0 || item->text.contains(u'\t') ? 24 : 0);
      return QSize(std::max(0, size.width() + padding - hidden), design::menuRowHeight);
    }
  }
  if (type == CT_HeaderSection) return QSize(size.width() + 28, design::tableHeaderHeight);
  if (type == CT_TabBarTab) {
    if (const auto* tab = qstyleoption_cast<const QStyleOptionTab*>(option)) return detail::tabBarTabSize(tab, widget);
  }
  if (type == CT_ProgressBar) return QSize(std::max(100, size.width()), 4);
  return QProxyStyle::sizeFromContents(type, option, size, widget);
}

int DesignStyle::pixelMetric(const PixelMetric metric, const QStyleOption* option, const QWidget* widget) const {
  switch (metric) {
    case PM_DefaultFrameWidth:
      return 1;
    case PM_ButtonDefaultIndicator:
      return 0;
    case PM_ButtonMargin:
      return design::buttonPaddingX;
    case PM_SmallIconSize:
    case PM_ButtonIconSize:
      return design::iconSize;
    case PM_ScrollBarExtent:
      return isThinScrollBar(widget) ? design::scrollBarWidth : design::fullScrollBarWidth;
    case PM_ScrollBarSliderMin:
      return isThinScrollBar(widget) ? 24 : design::fullScrollBarMinimumThumb;
    case PM_IndicatorWidth:
    case PM_IndicatorHeight:
    case PM_ExclusiveIndicatorWidth:
    case PM_ExclusiveIndicatorHeight:
      return 15;
    case PM_CheckBoxLabelSpacing:
    case PM_RadioButtonLabelSpacing:
      return 8;
    case PM_FocusFrameHMargin:
    case PM_FocusFrameVMargin:
      return design::focusWidth + design::focusOffset;
    case PM_MenuPanelWidth:
      return 1;
    case PM_MenuHMargin:
    case PM_MenuVMargin:
      return design::menuPadding;
    case PM_TabBarBaseOverlap:
      return 0;
    case PM_TabBarTabHSpace:
      return 8;
    case PM_TabBarTabVSpace:
      return 16;
    case PM_SplitterWidth:
      return 1;
    default:
      return QProxyStyle::pixelMetric(metric, option, widget);
  }
}

int DesignStyle::styleHint(const StyleHint hint, const QStyleOption* option, const QWidget* widget, QStyleHintReturn* result) const {
  switch (hint) {
    case SH_Menu_Mask:
    case SH_FocusFrame_Mask:
    case SH_ComboBox_Popup:
    case SH_EtchDisabledText:
    case SH_DitherDisabledText:
    case SH_UnderlineShortcut:
      return 0;
    case SH_FocusFrame_AboveWidget:
      return 1;
    case SH_Widget_Animate:
      return DesignSystem::instance().animationsEnabled() ? 1 : 0;
    case SH_Widget_Animation_Duration:
      return design::hoverDurationMs;
    case SH_Menu_SubMenuPopupDelay:
      return 180;
    default:
      return QProxyStyle::styleHint(hint, option, widget, result);
  }
}

QRect DesignStyle::subControlRect(const ComplexControl control, const QStyleOptionComplex* option, const SubControl sub, const QWidget* widget) const {
  if (control == CC_ComboBox) {
    if (const QRect rect = detail::comboBoxSubControlRect(option, sub); !rect.isNull()) return rect;
  }
  if (control == CC_SpinBox) {
    if (sub == SC_SpinBoxEditField || sub == SC_SpinBoxFrame || sub == SC_SpinBoxUp || sub == SC_SpinBoxDown)
      return detail::spinBoxSubControlRect(option, sub, widget);
  }
  if (control == CC_ScrollBar) {
    if (const auto* slider = qstyleoption_cast<const QStyleOptionSlider*>(option)) {
      if (sub == SC_ScrollBarGroove || sub == SC_ScrollBarSubLine || sub == SC_ScrollBarAddLine || sub == SC_ScrollBarSlider || sub == SC_ScrollBarSubPage ||
          sub == SC_ScrollBarAddPage)
        return detail::scrollBarSubControlRect(slider, sub, widget);
    }
  }
  return QProxyStyle::subControlRect(control, option, sub, widget);
}

QRect DesignStyle::subElementRect(const SubElement element, const QStyleOption* option, const QWidget* widget) const {
  if (element == SE_ShapedFrameContents || element == SE_FrameContents) {
    QRect contents;
    if (detail::shapedFrameContentsRect(option, widget, &contents)) return contents;
  }
  if (element == SE_HeaderLabel)
    return option->rect.adjusted(design::tableCellPaddingX, 0, -design::tableCellPaddingX, 0).intersected(QProxyStyle::subElementRect(element, option, widget));
  if (element == SE_ProgressBarGroove || element == SE_ProgressBarContents) return option->rect;
  if (const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option)) {
    QRect rect;
    if (detail::tableItemSubElementRect(element, item, widget, &rect)) return rect;
  }
  if (const auto* tabs = qstyleoption_cast<const QStyleOptionTabWidgetFrame*>(option); tabs && tabs->shape == QTabBar::RoundedNorth) {
    if (const QRect rect = detail::tabWidgetSubElementRect(element, tabs, widget); !rect.isNull()) return rect;
  }
  if (element == SE_LineEditContents && widget && (isPlainPathField(widget) || qobject_cast<const QAbstractSpinBox*>(widget->parentWidget())))
    return option->rect;
  if (element == SE_LineEditContents) return option->rect.adjusted(design::fieldPaddingX - 1, 1, 1 - design::fieldPaddingX, -1);
  if (element == SE_PushButtonContents) {
    const int inset = detail::buttonHorizontalPadding(widget);
    return option->rect.adjusted(inset, 6, -inset, -6);
  }
  return QProxyStyle::subElementRect(element, option, widget);
}

QIcon DesignStyle::standardIcon(const StandardPixmap standardIcon, const QStyleOption* option, const QWidget* widget) const {
  if (standardIcon == SP_LineEditClearButton) return m_lineEditClear;
  return QProxyStyle::standardIcon(standardIcon, option, widget);
}
}  // namespace uwf::ui
