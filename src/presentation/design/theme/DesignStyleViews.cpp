// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <QAbstractItemView>
#include <QApplication>
#include <QFontMetricsF>
#include <QListView>
#include <QPainter>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QStyleOptionHeader>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTextEdit>
#include <QTreeView>

#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/painting/TextPainting.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignStyleInternal.h"

namespace uwf::ui::detail {

using design::Color;

bool isFramelessScrollSurface(const QWidget* widget) {
  if (!widget) return false;
  if (qobject_cast<const QScrollArea*>(widget) || qobject_cast<const QListView*>(widget) || qobject_cast<const QTreeView*>(widget) ||
      qobject_cast<const QTableView*>(widget))
    return true;
  if (qobject_cast<const QTextEdit*>(widget) || qobject_cast<const QPlainTextEdit*>(widget)) return isPlainDocumentSurface(widget);
  return false;
}

namespace {
bool isStyledBackgroundScrollView(const QWidget* widget) {
  if (!widget) return false;
  if (isTransparentSurface(widget) || isPlainDocumentSurface(widget)) return false;
  if (isSoftSurface(widget)) return qobject_cast<const QAbstractScrollArea*>(widget) != nullptr;
  return qobject_cast<const QListView*>(widget) || qobject_cast<const QTreeView*>(widget) || qobject_cast<const QTableView*>(widget);
}
}  // namespace

bool wantsStyledScrollBackground(const QWidget* widget) {
  if (!widget || !widget->testAttribute(Qt::WA_StyledBackground)) return false;
  if (isSoftSurface(widget) && qobject_cast<const QAbstractScrollArea*>(widget)) return true;
  if (const auto* area = qobject_cast<const QAbstractScrollArea*>(widget->parentWidget()); area && area->viewport() == widget)
    return isStyledBackgroundScrollView(area);
  return false;
}

bool paintShapedFrame(const QStyleOption* option, QPainter* painter, const QWidget* widget) {
  if (isFramelessScrollSurface(widget)) return true;
  if (const auto* frame = qstyleoption_cast<const QStyleOptionFrame*>(option); frame && frame->frameShape == QFrame::NoFrame) return true;
  if (qobject_cast<const QTextEdit*>(widget) || qobject_cast<const QPlainTextEdit*>(widget)) {
    paintRounded(painter, option->rect, Qt::transparent, themeColor(Color::Line), 5);
    return true;
  }
  return false;
}

bool shapedFrameContentsRect(const QStyleOption* option, const QWidget* widget, QRect* out) {
  if (!widget || !out) return false;
  // Matches QToolTip padding without requiring a global QStyleSheetStyle proxy.
  if (widget->inherits("QTipLabel")) {
    *out = option->rect.adjusted(8, 5, -8, -5);
    return true;
  }
  if (qobject_cast<const QTreeView*>(widget) && isSoftSurface(widget) && !isTransparentSurface(widget)) {
    *out = option->rect.adjusted(5, 10, -5, -10);
    return true;
  }
  if (isFramelessScrollSurface(widget)) {
    *out = option->rect;
    return true;
  }
  return false;
}

void paintItemViewItem(const QStyle& style, const QStyleOption* option, QPainter* painter, const QWidget* widget, bool& fallbackToBase) {
  const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option);
  if (!item || item->features.testFlag(QStyleOptionViewItem::WrapText)) {
    fallbackToBase = true;
    return;
  }
  fallbackToBase = false;
  painter->save();
  painter->setLayoutDirection(item->direction);
  painter->setClipRect(item->rect, Qt::IntersectClip);
  const bool selected = item->state.testFlag(QStyle::State_Selected);
  if (item->backgroundBrush.style() != Qt::NoBrush)
    painter->fillRect(item->rect, item->backgroundBrush);
  else if (item->features.testFlag(QStyleOptionViewItem::Alternate))
    painter->fillRect(item->rect, item->palette.alternateBase());
  if (selected || item->state.testFlag(QStyle::State_MouseOver)) painter->fillRect(item->rect, themeColor(selected ? Color::Selected : Color::Hover));
  auto textBounds = style.subElementRect(QStyle::SE_ItemViewItemText, item, widget);
  textBounds.setTop(item->rect.top());
  textBounds.setHeight(item->rect.height());
  const auto group = isEnabled(item) ? QPalette::Active : QPalette::Disabled;
  painter->setPen(item->palette.color(group, selected ? QPalette::HighlightedText : QPalette::Text));
  const auto text = QFontMetricsF(item->font).elidedText(item->text, item->textElideMode, textBounds.width());
  const auto textInk = paintTextLine(*painter, textBounds, text, item->font, item->displayAlignment);
  const qreal center = textInk.isEmpty() ? QRectF(item->rect).center().y() : textInk.center().y();
  if (!item->icon.isNull()) {
    QRectF decoration = style.subElementRect(QStyle::SE_ItemViewItemDecoration, item, widget);
    decoration.moveTop(center - decoration.height() / 2);
    painter->save();
    if (!isEnabled(item)) painter->setOpacity(painter->opacity() * .5);
    paintIcon(*painter, item->icon, decoration);
    painter->restore();
  }
  if (item->features.testFlag(QStyleOptionViewItem::HasCheckIndicator)) {
    QStyleOption indicator(*item);
    indicator.rect = style.subElementRect(QStyle::SE_ItemViewItemCheckIndicator, item, widget);
    indicator.state &= ~(QStyle::State_On | QStyle::State_Off | QStyle::State_NoChange);
    indicator.state |= item->checkState == Qt::Checked            ? QStyle::State_On
                       : item->checkState == Qt::PartiallyChecked ? QStyle::State_NoChange
                                                                  : QStyle::State_Off;
    painter->save();
    painter->translate(0, center - QRectF(indicator.rect).center().y());
    style.drawPrimitive(QStyle::PE_IndicatorItemViewItemCheck, &indicator, painter, widget);
    painter->restore();
  }
  painter->restore();
}

void paintItemViewDecorations(const QStyleOption* option, QPainter* painter, const QWidget* widget) {
  const auto* item = qstyleoption_cast<const QStyleOptionViewItem*>(option);
  painter->save();
  const auto* view = qobject_cast<const QAbstractItemView*>(widget);
  const bool spaceBelow = !view || option->rect.bottom() < view->viewport()->rect().bottom();
  if (spaceBelow && (!item || !item->index.isValid() || item->index.row() + 1 < item->index.model()->rowCount(item->index.parent()))) {
    painter->setPen(themeColor(Color::LineSoft));
    painter->drawLine(option->rect.bottomLeft(), option->rect.bottomRight());
  }
  if (item && item->state.testFlag(QStyle::State_Selected) && item->index.column() == 0) {
    const QRect bar = QStyle::visualRect(option->direction, option->rect, QRect(option->rect.left(), option->rect.top(), 3, option->rect.height()));
    painter->fillRect(bar, themeColor(Color::Accent));
  }
  painter->restore();
}

void paintHeaderControl(const QStyle& style, const QStyleOption* option, QPainter* painter, const QWidget* widget) {
  const auto* header = qstyleoption_cast<const QStyleOptionHeader*>(option);
  if (!header) return;
  painter->save();
  painter->setClipRect(option->rect, Qt::IntersectClip);
  style.drawControl(QStyle::CE_HeaderSection, header, painter, widget);
  QStyleOptionHeaderV2 subopt;
  if (const auto* v2 = qstyleoption_cast<const QStyleOptionHeaderV2*>(option))
    subopt = *v2;
  else
    static_cast<QStyleOptionHeader&>(subopt) = *header;
  subopt.rect = style.subElementRect(QStyle::SE_HeaderLabel, header, widget);
  if (subopt.rect.isValid()) style.drawControl(QStyle::CE_HeaderLabel, &subopt, painter, widget);
  if (header->sortIndicator != QStyleOptionHeader::None) {
    subopt.rect = style.subElementRect(QStyle::SE_HeaderArrow, option, widget);
    style.drawPrimitive(QStyle::PE_IndicatorHeaderArrow, &subopt, painter, widget);
  }
  painter->restore();
}

void paintHeaderEmptyArea(const QStyleOption* option, QPainter* painter) {
  painter->save();
  painter->fillRect(option->rect, themeColor(Color::SurfaceSoft));
  painter->setPen(themeColor(Color::Line));
  painter->drawLine(option->rect.bottomLeft(), option->rect.bottomRight());
  painter->restore();
}

void paintHeader(const QStyle::ControlElement element, const QStyleOptionHeader* header, QPainter* painter, const QWidget* widget) {
  painter->save();
  painter->setLayoutDirection(header->direction);
  if (element != QStyle::CE_HeaderLabel) {
    painter->fillRect(header->rect, themeColor(Color::SurfaceSoft));
    painter->setPen(themeColor(Color::Line));
    painter->drawLine(header->rect.bottomLeft(), header->rect.bottomRight());
  }
  if (element == QStyle::CE_HeaderSection) {
    painter->restore();
    return;
  }
  painter->setPen(themeColor(Color::Muted));
  QFont font = widget ? widget->font() : QApplication::font();
  font.setPixelSize(design::smallFontSize);
  font.setWeight(QFont::Medium);
  painter->setFont(font);
  paintTextLine(*painter, header->rect, header->text, font, Qt::AlignVCenter | header->textAlignment);
  painter->restore();
}

bool tableItemSubElementRect(const QStyle::SubElement element, const QStyleOptionViewItem* item, const QWidget* widget, QRect* out) {
  if (!item || !qobject_cast<const QTableView*>(widget) || !out) return false;
  const QRect content = item->rect.adjusted(design::tableCellPaddingX, 0, -design::tableCellPaddingX, 0);
  const int checkWidth = item->features.testFlag(QStyleOptionViewItem::HasCheckIndicator) ? 22 : 0;
  const int iconWidth = item->features.testFlag(QStyleOptionViewItem::HasDecoration) ? item->decorationSize.width() + 7 : 0;
  QRect result;
  if (element == QStyle::SE_ItemViewItemCheckIndicator)
    result = QRect(content.left(), content.top() + (content.height() - 15) / 2, 15, 15);
  else if (element == QStyle::SE_ItemViewItemDecoration)
    result = QRect(content.left() + checkWidth, content.top() + (content.height() - item->decorationSize.height()) / 2, item->decorationSize.width(),
                   item->decorationSize.height());
  else if (element == QStyle::SE_ItemViewItemText)
    result = content.adjusted(checkWidth + iconWidth, 0, 0, 0);
  else
    return false;
  *out = QStyle::visualRect(item->direction, item->rect, result);
  return true;
}

}  // namespace uwf::ui::detail
