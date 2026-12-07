// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/navigation/NavigationListDelegate.h"

#include <QFontMetrics>
#include <QListView>
#include <QPainter>
#include <QStyle>
#include <cstdint>

#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/painting/ItemHighlight.h"
#include "presentation/design/painting/TextPainting.h"
#include "presentation/design/theme/DesignSystem.h"
#include "presentation/models/ItemRoles.h"

namespace uwf::ui {

NavigationListDelegate::NavigationListDelegate(QListView* view) : QStyledItemDelegate(view), m_view(view) {}

QSize NavigationListDelegate::sizeHint(const QStyleOptionViewItem&, const QModelIndex& index) const {
  Q_UNUSED(index);
  return {150, 37};
}

void NavigationListDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const {
  const auto& system = DesignSystem::instance();
  const bool heading = index.data(presentation::SeparatorRole).toBool();
  auto font = option.font;
  font.setPixelSize(heading ? 11 : 13);
  painter->save();
  painter->setLayoutDirection(option.direction);
  painter->setFont(font);
  if (heading) {
    painter->setPen(system.color(design::Color::Faint));
    paintTextLine(*painter, option.rect.adjusted(11, 11, -11, -7), index.data().toString(), font);
  } else {
    const bool selected = index.data(Qt::CheckStateRole).toInt() == Qt::Checked;
    const QWidget* host = m_view ? m_view->viewport() : option.widget;
    const qreal hover = ItemHighlight::opacity(host, static_cast<std::uint64_t>(index.row()), option.state.testFlag(QStyle::State_MouseOver));
    const auto fill = DesignSystem::mix(selected ? system.color(design::Color::Selected) : QColor(Qt::transparent), system.color(design::Color::Hover), hover);
    paintControlShape(*painter, option.rect, 4, fill);
    const auto visual = [&](const QRect& bounds) { return QStyle::visualRect(option.direction, option.rect, bounds); };
    const QIcon icon = cachedResourceIcon(index.data(presentation::IconResourceRole).toString());
    QRectF glyph(option.rect.left() + 12, QRectF(option.rect).center().y() - 18 / 2.0, 18, 18);
    if (option.direction == Qt::RightToLeft) glyph.moveLeft(option.rect.left() + option.rect.right() + 1 - glyph.right());
    paintIcon(*painter, icon, glyph, system.color(index.data(presentation::SystemMetadataRole).toBool() ? design::Color::Accent : design::Color::Muted));
    painter->setPen(system.color(design::Color::Text));
    paintTextLine(*painter, visual(option.rect.adjusted(40, 0, -12, 0)),
                  QFontMetrics(font).elidedText(index.data().toString(), Qt::ElideRight, option.rect.width() - 52), font);
  }
  painter->restore();
}

}  // namespace uwf::ui

#include "moc_NavigationListDelegate.cpp"
