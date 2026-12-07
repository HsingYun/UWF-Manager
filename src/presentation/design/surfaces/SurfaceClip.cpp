// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/design/surfaces/SurfaceClip.h"

#include <QPainter>
#include <QPainterPath>
#include <algorithm>

#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {

SurfaceClip::SurfaceClip(QObject* parent) : QGraphicsEffect(parent) {}

void SurfaceClip::setFrame(const Qt::Edges edges, const int radius) {
  m_edges = edges;
  if (m_radius != radius) m_mask = {};
  m_radius = radius;
  update();
}

void SurfaceClip::setBorderColor(const design::Color color, const qreal opacity) {
  m_borderColor = color;
  m_borderOpacity = qBound(qreal{0}, opacity, qreal{1});
  update();
}

void SurfaceClip::ensureMask(const QSize& physicalSize, const qreal scale) {
  if (m_mask.size() == physicalSize && qFuzzyCompare(m_mask.devicePixelRatio(), scale)) return;
  m_mask = QImage(physicalSize, QImage::Format_Alpha8);
  m_mask.setDevicePixelRatio(scale);
  m_mask.fill(0);
  const QRectF bounds(QPointF(), QSizeF(physicalSize) / scale);
  QPainter mask(&m_mask);
  mask.setRenderHint(QPainter::Antialiasing);
  mask.setPen(Qt::NoPen);
  mask.setBrush(Qt::white);
  mask.drawRoundedRect(bounds, m_radius, m_radius);
}

void SurfaceClip::paintBorder(QPainter& painter, const QRectF& bounds) const {
  if (!m_edges) return;
  auto line = DesignSystem::instance().color(m_borderColor);
  line.setAlpha(qRound(line.alpha() * m_borderOpacity));
  if (line.alpha() == 0) return;
  if (m_edges == (Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge)) {
    const QRectF inner = bounds.adjusted(1, 1, -1, -1);
    if (inner.width() > 0 && inner.height() > 0) {
      QPainterPath frame;
      frame.addRect(bounds);
      const qreal innerRadius = std::clamp(static_cast<qreal>(m_radius - 1), 0.0, std::min(inner.width(), inner.height()) / 2);
      frame.addRoundedRect(inner, innerRadius, innerRadius);
      frame.setFillRule(Qt::OddEvenFill);
      painter.fillPath(frame, line);
    } else {
      painter.fillRect(bounds, line);
    }
  } else {
    if (m_edges.testFlag(Qt::LeftEdge)) painter.fillRect(QRectF(0, 0, 1, bounds.height()), line);
    if (m_edges.testFlag(Qt::TopEdge)) painter.fillRect(QRectF(0, 0, bounds.width(), 1), line);
    if (m_edges.testFlag(Qt::RightEdge)) painter.fillRect(QRectF(bounds.width() - 1, 0, 1, bounds.height()), line);
    if (m_edges.testFlag(Qt::BottomEdge)) painter.fillRect(QRectF(0, bounds.height() - 1, bounds.width(), 1), line);
  }
}

void SurfaceClip::draw(QPainter* painter) {
  QPoint offset;
  const auto source = sourcePixmap(Qt::LogicalCoordinates, &offset, NoPad);
  if (source.isNull()) return;
  const qreal scale = source.devicePixelRatio();
  const QRectF bounds(QPointF(), source.deviceIndependentSize());
  if (m_radius <= 0) {
    painter->drawPixmap(offset, source);
    painter->save();
    painter->translate(offset);
    painter->setRenderHint(QPainter::Antialiasing);
    paintBorder(*painter, bounds);
    painter->restore();
    return;
  }
  ensureMask(source.size(), scale);
  QImage content = source.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
  content.setDevicePixelRatio(scale);
  {
    QPainter composite(&content);
    composite.setRenderHint(QPainter::Antialiasing);
    paintBorder(composite, bounds);
    composite.setCompositionMode(QPainter::CompositionMode_DestinationIn);
    composite.drawImage(QPointF(), m_mask);
  }
  painter->drawImage(offset, content);
}

}  // namespace uwf::ui
