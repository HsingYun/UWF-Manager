// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/tables/ItemDelegate.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QFont>
#include <QFontMetrics>
#include <QHelpEvent>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QToolTip>
#include <cmath>

#include "presentation/design/painting/BadgePainting.h"
#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/painting/TextPainting.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/models/ItemRoles.h"

namespace uwf::ui {
namespace {
QColor itemStatusColor(const presentation::ItemStatus status) {
  const auto& theme = DesignSystem::instance();
  switch (status) {
    case presentation::ItemStatus::Removed:
    case presentation::ItemStatus::Failed:
    case presentation::ItemStatus::Error:
      return theme.color(design::Color::Danger);
    case presentation::ItemStatus::Unsupported:
    case presentation::ItemStatus::Warning:
      return theme.color(design::Color::Warning);
    case presentation::ItemStatus::Added:
    case presentation::ItemStatus::Success:
      return theme.color(design::Color::Success);
    case presentation::ItemStatus::Information:
      return theme.color(design::Color::Accent);
    case presentation::ItemStatus::Normal:
      return theme.color(design::Color::Text);
    case presentation::ItemStatus::Muted:
      return theme.color(design::Color::Muted);
    case presentation::ItemStatus::Faint:
      return theme.color(design::Color::Faint);
  }
  return theme.color(design::Color::Text);
}

QIcon itemStatusIcon(const presentation::ItemStatus status) {
  const QString resource = status == presentation::ItemStatus::Error     ? QStringLiteral(":/icons/status_error.svg")
                           : status == presentation::ItemStatus::Warning ? QStringLiteral(":/icons/status_warning.svg")
                           : status == presentation::ItemStatus::Success ? QStringLiteral(":/icons/status_success.svg")
                                                                         : QStringLiteral(":/icons/info.svg");
  return coloredSvgIcon(resource, itemStatusColor(status));
}

QIcon composeWithBadge(const QIcon& base, presentation::ItemBadge badge, const qreal dpr) {
  constexpr int kLogical = 16;
  // Twofold supersampling improves SVG edges at small icon sizes.
  const qreal renderScale = dpr * 2.0;
  const int kPx = static_cast<int>(std::lround(kLogical * renderScale));

  QPixmap pm(kPx, kPx);
  pm.setDevicePixelRatio(renderScale);
  pm.fill(Qt::transparent);

  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing);
  p.setRenderHint(QPainter::SmoothPixmapTransform);
  paintIcon(p, base, QRectF(0, 0, kLogical, kLogical));

  if (badge != presentation::ItemBadge::None) {
    auto& tm = DesignSystem::instance();
    const QColor bg = badge == presentation::ItemBadge::Add ? tm.color(design::Color::Success) : tm.color(design::Color::Danger);
    constexpr qreal kBadge = 7.0;
    constexpr QRectF br(kLogical - kBadge, kLogical - kBadge, kBadge, kBadge);
    p.setPen(Qt::NoPen);
    p.setBrush(bg);
    p.drawEllipse(br);

    QPen sym(Qt::white, 1.2);
    sym.setCapStyle(Qt::RoundCap);
    p.setPen(sym);
    constexpr qreal cx = br.center().x();
    constexpr qreal cy = br.center().y();
    constexpr qreal half = 1.7;
    p.drawLine(QPointF(cx - half, cy), QPointF(cx + half, cy));
    if (badge == presentation::ItemBadge::Add) {
      p.drawLine(QPointF(cx, cy - half), QPointF(cx, cy + half));
    }
  }
  p.end();

  QIcon result;
  result.addPixmap(pm);
  return result;
}
}  // namespace
ItemDelegate::ItemDelegate(QObject* parent) : QStyledItemDelegate(parent) {
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, [this] { m_badgedIcons.clear(); });
}
QIcon ItemDelegate::statusBadgeIcon(const presentation::ItemStatus status) {
  if (status == presentation::ItemStatus::Success) return cachedResourceIcon(QStringLiteral(":/icons/check.svg"));
  if (status == presentation::ItemStatus::Error || status == presentation::ItemStatus::Failed)
    return cachedResourceIcon(QStringLiteral(":/icons/status_error.svg"));
  return {};
}
bool ItemDelegate::helpEvent(QHelpEvent* event, QAbstractItemView* view, const QStyleOptionViewItem& option, const QModelIndex& index) {
  if (event && event->type() == QEvent::ToolTip && view && index.isValid()) {
    const QString display = index.data(Qt::DisplayRole).toString();
    if (index.data(Qt::ToolTipRole).toString() == display && !index.data(presentation::StatusBadgeRole).toBool() &&
        !index.data(presentation::SecondaryTextRole).isValid()) {
      QStyleOptionViewItem item(option);
      initStyleOption(&item, index);
      const QRect textRect = view->style()->subElementRect(QStyle::SE_ItemViewItemText, &item, view);
      if (QFontMetricsF(item.font).elidedText(item.text, item.textElideMode, textRect.width()) == item.text) {
        QToolTip::hideText();
        return true;
      }
    }
  }
  return QStyledItemDelegate::helpEvent(event, view, option, index);
}
QSize ItemDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const {
  if (index.data(presentation::StatusBadgeRole).toBool()) {
    QStyleOptionViewItem item(option);
    initStyleOption(&item, index);
    auto font = item.font;
    font.setPixelSize(11);
    font.setWeight(QFont::Normal);
    const auto status = static_cast<presentation::ItemStatus>(index.data(presentation::StatusRole).toInt());
    const auto badge = statusBadgeSize(item.text, font, statusBadgeIcon(status));
    QSize size(badge.width() + design::tableCellPaddingX * 2, badge.height());
    if (m_rowHeight > 0) size.setHeight(std::max(m_rowHeight, size.height()));
    return size;
  }
  if (const auto secondary = index.data(presentation::SecondaryTextRole); secondary.isValid()) {
    QStyleOptionViewItem item(option);
    initStyleOption(&item, index);
    const int leading = design::tableCellPaddingX + (item.icon.isNull() ? 0 : item.decorationSize.width() + 7);
    auto primaryFont = item.font;
    primaryFont.setPixelSize(13);
    auto secondaryFont = item.font;
    secondaryFont.setPixelSize(11);
    secondaryFont.setFamilies(DesignSystem::monospaceFamilies());
    const qreal textWidth =
        std::max(QFontMetricsF(primaryFont).horizontalAdvance(item.text), QFontMetricsF(secondaryFont).horizontalAdvance(secondary.toString()));
    QSize size(leading + static_cast<int>(std::ceil(textWidth)) + design::tableCellPaddingX, 40);
    if (m_rowHeight > 0) size.setHeight(std::max(m_rowHeight, size.height()));
    return size;
  }
  auto size = QStyledItemDelegate::sizeHint(option, index);
  if (m_rowHeight > 0) size.setHeight(std::max(m_rowHeight, size.height()));
  return size;
}
void ItemDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const {
  if (index.data(presentation::StatusBadgeRole).toBool()) {
    QStyleOptionViewItem item(option);
    initStyleOption(&item, index);
    const auto text = item.text;
    item.text.clear();
    item.icon = {};
    item.features.setFlag(QStyleOptionViewItem::HasDecoration, false);
    const auto* style = item.widget ? item.widget->style() : QApplication::style();
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, item.widget);
    const auto status = static_cast<presentation::ItemStatus>(index.data(presentation::StatusRole).toInt());
    const bool success = status == presentation::ItemStatus::Success;
    const bool error = status == presentation::ItemStatus::Error || status == presentation::ItemStatus::Failed;
    const bool warning = status == presentation::ItemStatus::Warning || status == presentation::ItemStatus::Unsupported;
    const auto foreground = success ? design::Color::Success : error ? design::Color::Danger : warning ? design::Color::Warning : design::Color::Muted;
    const auto background = success   ? design::Color::SuccessBg
                            : error   ? design::Color::DangerBg
                            : warning ? design::Color::WarningBg
                                      : design::Color::SurfaceSoft;
    const auto glyph = statusBadgeIcon(status);
    auto font = item.font;
    font.setPixelSize(11);
    font.setWeight(QFont::Normal);
    const auto size = statusBadgeSize(text, font, glyph);
    const QRect badge = QStyle::visualRect(
        item.direction, item.rect,
        QRect(item.rect.left() + design::tableCellPaddingX, item.rect.top() + (item.rect.height() - size.height()) / 2, size.width(), size.height()));
    painter->save();
    painter->setClipRect(item.rect, Qt::IntersectClip);
    if (!item.state.testFlag(QStyle::State_Enabled)) painter->setOpacity(painter->opacity() * .42);
    paintStatusBadge(*painter, badge, text, font, glyph, foreground, background, item.direction);
    painter->restore();
    return;
  }
  const auto secondary = index.data(presentation::SecondaryTextRole);
  if (!secondary.isValid()) {
    QStyledItemDelegate::paint(painter, option, index);
    return;
  }
  QStyleOptionViewItem item(option);
  initStyleOption(&item, index);
  const auto title = item.text;
  const auto glyph = item.icon;
  const auto* style = item.widget ? item.widget->style() : QApplication::style();
  QRectF decoration = style->subElementRect(QStyle::SE_ItemViewItemDecoration, &item, item.widget);
  const int leading = design::tableCellPaddingX + (glyph.isNull() ? 0 : item.decorationSize.width() + 7);
  item.text.clear();
  item.icon = {};
  item.features.setFlag(QStyleOptionViewItem::HasDecoration, false);
  style->drawControl(QStyle::CE_ItemViewItem, &item, painter, item.widget);
  const QRect text = QStyle::visualRect(item.direction, item.rect, item.rect.adjusted(leading, 0, -design::tableCellPaddingX, 0));
  painter->save();
  painter->setLayoutDirection(item.direction);
  painter->setClipRect(item.rect, Qt::IntersectClip);
  if (!item.state.testFlag(QStyle::State_Enabled)) painter->setOpacity(painter->opacity() * .5);
  const auto& colors = DesignSystem::instance();
  painter->setPen(colors.color(design::Color::Text));
  auto font = item.font;
  font.setPixelSize(13);
  const qreal center = QRectF(item.rect).center().y();
  auto textInk =
      paintTextLine(*painter, QRectF(text.left(), center - 20, text.width(), 21), QFontMetricsF(font).elidedText(title, Qt::ElideRight, text.width()), font);
  font.setPixelSize(11);
  font.setFamilies(DesignSystem::monospaceFamilies());
  painter->setPen(colors.color(design::Color::Muted));
  textInk = textInk.united(paintTextLine(*painter, QRectF(text.left(), center + 3, text.width(), 17),
                                         QFontMetricsF(font).elidedText(secondary.toString(), Qt::ElideMiddle, text.width()), font));
  if (!glyph.isNull()) {
    decoration.moveTop((textInk.isEmpty() ? center : textInk.center().y()) - decoration.height() / 2);
    paintIcon(*painter, glyph, decoration);
  }
  painter->restore();
}
void ItemDelegate::initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const {
  QStyledItemDelegate::initStyleOption(option, index);
  const auto status = index.data(presentation::StatusRole);
  if (status.isValid()) {
    const auto ink = itemStatusColor(static_cast<presentation::ItemStatus>(status.toInt()));
    option->palette.setBrush(QPalette::Text, ink);
    option->palette.setBrush(QPalette::HighlightedText, ink);
  }
  if (index.data(presentation::MonospaceRole).toBool()) {
    option->font.setFamilies(DesignSystem::monospaceFamilies());
    option->font.setPixelSize(12);
    option->font.setLetterSpacing(QFont::AbsoluteSpacing, -.15);
    option->fontMetrics = QFontMetrics(option->font);
  }
  if (const auto rowStatus = index.data(presentation::RowStatusRole);
      rowStatus.isValid() && rowStatus.toInt() == static_cast<int>(presentation::ItemStatus::Error)) {
    const auto& colors = DesignSystem::instance();
    option->backgroundBrush = DesignSystem::mix(colors.color(design::Color::Surface), colors.color(design::Color::DangerBg), .42);
  }
  const auto resource = index.data(presentation::IconResourceRole).toString();
  if (!resource.isEmpty()) {
    option->icon = coloredSvgIcon(resource, DesignSystem::instance().color(design::Color::Text));
    const auto badge = index.data(presentation::BadgeRole);
    if (badge.isValid()) {
      const auto dpr = option->widget ? option->widget->devicePixelRatioF() : 1.0;
      const QString key = resource + QLatin1Char('|') + QString::number(badge.toInt()) + QLatin1Char('|') + QString::number(dpr);
      auto found = m_badgedIcons.constFind(key);
      if (found == m_badgedIcons.cend()) {
        m_badgedIcons.insert(key, composeWithBadge(option->icon, static_cast<presentation::ItemBadge>(badge.toInt()), dpr));
        found = m_badgedIcons.constFind(key);
      }
      option->icon = *found;
    }
  } else if (index.data(presentation::StatusIconRole).toBool() && status.isValid()) {
    option->icon = itemStatusIcon(static_cast<presentation::ItemStatus>(status.toInt()));
  }
  if (!option->icon.isNull()) {
    option->features |= QStyleOptionViewItem::HasDecoration;
    option->decorationSize = option->icon.actualSize(option->decorationSize);
  }
  if (index.data(presentation::SeparatorRole).toBool()) {
    option->font.setWeight(QFont::Medium);
    option->fontMetrics = QFontMetrics(option->font);
  }
}
}  // namespace uwf::ui
#include "moc_ItemDelegate.cpp"
