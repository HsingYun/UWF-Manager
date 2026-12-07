// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/layout/Surface.h"

#include <QPainter>
#include <QtMath>

#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/surfaces/SurfaceClip.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
Surface::Surface(const design::Color fill, QWidget* parent) : QWidget(parent), m_fill(fill) {
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, qOverload<>(&QWidget::update));
}
void Surface::setFill(const design::Color fill) {
  m_fill = fill;
  update();
}
void Surface::setFillEnabled(const bool enabled) {
  m_fillEnabled = enabled;
  update();
}
void Surface::setBackdropOpacity(const int percent) {
  m_backdropOpacity = qBound(0, percent, 100);
  update();
}
void Surface::setBorder(const Qt::Edges edges, const int radius) {
  m_edges = edges;
  m_radius = radius;
  if (m_clip) m_clip->setFrame(edges, radius);
  update();
}
void Surface::setBorderColor(const design::Color color, const qreal opacity) {
  m_borderColor = color;
  m_borderOpacity = qBound(qreal{0}, opacity, qreal{1});
  if (m_clip) m_clip->setBorderColor(m_borderColor, m_borderOpacity);
  update();
}
void Surface::setClipContent(const bool clip) {
  if (!m_clip && clip) {
    m_clip = new SurfaceClip(this);
    setGraphicsEffect(m_clip);
  }
  if (m_clip) {
    m_clip->setFrame(m_edges, m_radius);
    m_clip->setBorderColor(m_borderColor, m_borderOpacity);
    m_clip->setEnabled(clip);
  }
  update();
}
void Surface::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  const auto& designSystem = DesignSystem::instance();
  auto fill = designSystem.color(m_fill);
  if (!m_fillEnabled) fill.setAlpha(0);
  if (m_fillEnabled && isSystemBackdropActive(window())) fill.setAlpha(qRound(fill.alpha() * m_backdropOpacity / 100.0));
  if (m_fillEnabled && fill.alpha() == 0 && m_backdropOpacity == 0) {
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), Qt::transparent);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
  }
  if (m_clip && m_clip->isEnabled()) {
    if (fill.alpha() > 0) painter.fillRect(rect(), fill);
    return;
  }
  if (fill.alpha() > 0) {
    painter.setRenderHint(QPainter::Antialiasing, m_radius > 0);
    painter.setBrush(fill);
    painter.setPen(Qt::NoPen);
    if (m_radius > 0)
      painter.drawRoundedRect(QRectF(rect()), m_radius, m_radius);
    else
      painter.fillRect(rect(), fill);
  }
  if (!m_edges) return;
  auto border = designSystem.color(m_borderColor);
  border.setAlpha(qRound(border.alpha() * m_borderOpacity));
  if (border.alpha() == 0) return;
  if (m_radius > 0 && m_edges == (Qt::LeftEdge | Qt::TopEdge | Qt::RightEdge | Qt::BottomEdge)) {
    paintControlShape(painter, QRectF(rect()), m_radius, {}, border);
  } else {
    painter.setRenderHint(QPainter::Antialiasing, false);
    if (m_edges.testFlag(Qt::LeftEdge)) painter.fillRect(0, 0, 1, height(), border);
    if (m_edges.testFlag(Qt::TopEdge)) painter.fillRect(0, 0, width(), 1, border);
    if (m_edges.testFlag(Qt::RightEdge)) painter.fillRect(width() - 1, 0, 1, height(), border);
    if (m_edges.testFlag(Qt::BottomEdge)) painter.fillRect(0, height() - 1, width(), 1, border);
  }
}
}  // namespace uwf::ui

#include "moc_Surface.cpp"
