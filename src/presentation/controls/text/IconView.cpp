// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/text/IconView.h"

#include <QPainter>

#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {

IconView::IconView(const QIcon& icon, const int size, const std::optional<design::Color> color, QWidget* parent)
    : QWidget(parent), m_icon(icon), m_size(size), m_color(color) {
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  resize(size, size);
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, qOverload<>(&QWidget::update));
}

void IconView::setIcon(const QIcon& icon) {
  m_icon = icon;
  update();
}

void IconView::setColorRole(const design::Color color) {
  m_color = color;
  update();
}

void IconView::setOpticalCentering(const bool enabled) {
  if (m_opticalCentering == enabled) return;
  m_opticalCentering = enabled;
  update();
}

void IconView::setVerticalAlignmentOffset(const qreal offset) {
  if (qFuzzyCompare(m_verticalOffset + 1.0, offset + 1.0)) return;
  m_verticalOffset = offset;
  update();
}

QSize IconView::sizeHint() const {
  const auto margins = contentsMargins();
  return {m_size + margins.left() + margins.right(), m_size + margins.top() + margins.bottom()};
}

QSize IconView::minimumSizeHint() const { return sizeHint(); }

void IconView::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  if (!isEnabled()) painter.setOpacity(painter.opacity() * .42);
  const QRect bounds = contentsRect();
  paintIcon(painter, m_icon,
            QRectF(bounds.left() + (bounds.width() - m_size) / 2.0, bounds.top() + (bounds.height() - m_size) / 2.0 + m_verticalOffset, m_size, m_size),
            m_color ? DesignSystem::instance().color(*m_color) : QColor{}, m_opticalCentering);
}

}  // namespace uwf::ui

#include "moc_IconView.cpp"
