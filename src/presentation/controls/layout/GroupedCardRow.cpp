// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/layout/GroupedCardRow.h"

#include <QPainter>
#include <algorithm>

#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {

GroupedCardRow::GroupedCardRow(const bool heading, QWidget* parent) : QWidget(parent), m_heading(heading) {
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, qOverload<>(&QWidget::update));
}

void GroupedCardRow::setHeading(const bool heading) {
  if (m_heading == heading) return;
  m_heading = heading;
  update();
}

void GroupedCardRow::setLastInGroup(const bool last) {
  if (m_lastInGroup == last) return;
  m_lastInGroup = last;
  update();
}

void GroupedCardRow::setGroupGap(const int gap) {
  const int clamped = std::max(0, gap);
  if (m_groupGap == clamped) return;
  m_groupGap = clamped;
  update();
}

void GroupedCardRow::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing);
  QRectF bounds(rect());
  if (m_lastInGroup) bounds.setBottom(bounds.bottom() - m_groupGap);
  if (bounds.width() <= 0 || bounds.height() <= 0) return;
  painter.setClipRect(bounds, Qt::IntersectClip);
  auto frame = bounds;
  if (m_heading) {
    if (!m_lastInGroup) frame.setBottom(frame.bottom() + 6);
  } else {
    frame.setTop(frame.top() - 6);
    if (!m_lastInGroup) frame.setBottom(frame.bottom() + 6);
  }
  const auto& colors = DesignSystem::instance();
  paintControlShape(painter, frame, 6, colors.color(m_heading ? design::Color::SurfaceSoft : design::Color::Surface), colors.color(design::Color::LineStrong));
  if (!m_lastInGroup) {
    painter.setPen(colors.color(design::Color::LineStrong));
    painter.drawLine(QPointF(0, bounds.bottom() - .5), QPointF(bounds.right(), bounds.bottom() - .5));
  }
}

}  // namespace uwf::ui

#include "moc_GroupedCardRow.cpp"
