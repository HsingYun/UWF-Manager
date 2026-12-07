// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/feedback/BusyIndicator.h"

#include <QEvent>
#include <QPainter>
#include <algorithm>

#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
BusyIndicator::BusyIndicator(QWidget* parent) : QWidget(parent) {
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  setFocusPolicy(Qt::NoFocus);
  m_rotation.setDuration(design::spinnerDurationMs);
  m_rotation.setStartValue(0.0);
  m_rotation.setEndValue(360.0);
  m_rotation.setLoopCount(-1);
  connect(&m_rotation, &QVariantAnimation::valueChanged, this, qOverload<>(&QWidget::update));
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, qOverload<>(&QWidget::update));
  connect(&DesignSystem::instance(), &DesignSystem::animationsEnabledChanged, this, &BusyIndicator::syncAnimation);
}
QSize BusyIndicator::sizeHint() const { return {24, 24}; }
void BusyIndicator::setColorRole(const design::Color role) {
  m_color = role;
  update();
}
void BusyIndicator::setStrokeWidth(const qreal width) {
  m_strokeWidth = width;
  update();
}
void BusyIndicator::setVerticalAlignmentOffset(const qreal offset) {
  if (qFuzzyCompare(m_verticalOffset + 1.0, offset + 1.0)) return;
  m_verticalOffset = offset;
  update();
}
void BusyIndicator::syncAnimation() {
  if (isVisible() && isEnabled() && DesignSystem::instance().animationsEnabled()) {
    if (m_rotation.state() != QAbstractAnimation::Running) m_rotation.start();
  } else {
    m_rotation.stop();
  }
}
void BusyIndicator::paintEvent(QPaintEvent*) {
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing);
  const qreal baseOpacity = isEnabled() ? 1.0 : .42;
  const qreal side = std::min(width(), height());
  painter.translate(width() / 2.0, height() / 2.0 + m_verticalOffset);
  painter.scale(side / 24.0, side / 24.0);
  painter.rotate(m_rotation.currentValue().toReal());
  const QColor ink = DesignSystem::instance().color(m_color);
  painter.setPen(QPen(ink, m_strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  painter.setBrush(Qt::NoBrush);
  painter.setOpacity(baseOpacity * .2);
  painter.drawEllipse(QRectF(-8, -8, 16, 16));
  painter.setOpacity(baseOpacity);
  painter.drawArc(QRectF(-8, -8, 16, 16), 0, 90 * 16);
}
void BusyIndicator::showEvent(QShowEvent* event) {
  QWidget::showEvent(event);
  syncAnimation();
}
void BusyIndicator::hideEvent(QHideEvent* event) {
  m_rotation.stop();
  QWidget::hideEvent(event);
}
void BusyIndicator::changeEvent(QEvent* event) {
  QWidget::changeEvent(event);
  if (event->type() == QEvent::EnabledChange) {
    syncAnimation();
    update();
  }
}
}  // namespace uwf::ui
#include "moc_BusyIndicator.cpp"
