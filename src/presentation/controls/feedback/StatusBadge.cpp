// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/feedback/StatusBadge.h"

#include <QPainter>

#include "presentation/design/painting/BadgePainting.h"

namespace uwf::ui {
StatusBadge::StatusBadge(QWidget* parent) : TextLabel({}, TextStyle::Eyebrow, parent) { setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed); }
QSize StatusBadge::measureSize(const QString& text, const QFont& font, const QIcon& icon) { return statusBadgeSize(text, font, icon); }
void StatusBadge::setTone(const design::Color foreground, const design::Color background) {
  m_foreground = foreground;
  m_background = background;
  update();
}
void StatusBadge::setIcon(const QIcon& icon) {
  m_icon = icon;
  updateGeometry();
  update();
}
QSize StatusBadge::sizeHint() const {
  const auto margins = contentsMargins();
  return statusBadgeSize(text(), font(), m_icon) + QSize(margins.left() + margins.right(), margins.top() + margins.bottom());
}
QSize StatusBadge::minimumSizeHint() const { return sizeHint(); }
void StatusBadge::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  if (!isEnabled()) painter.setOpacity(painter.opacity() * .42);
  paintStatusBadge(painter, contentsRect(), text(), font(), m_icon, m_foreground, m_background, layoutDirection());
}
}  // namespace uwf::ui

#include "moc_StatusBadge.cpp"
