// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/navigation/CaptionButton.h"

#include <QEvent>
#include <QPainter>
#include <QPen>

#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {

CaptionButton::CaptionButton(const Kind kind, QWidget* parent) : QPushButton(parent), m_kind(kind) {
  setFixedSize(43, 49);
  setFocusRadius(this, 0);
  syncWindowObserver();
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, qOverload<>(&QWidget::update));
}

CaptionButton::~CaptionButton() {
  if (m_observedWindow) m_observedWindow->removeEventFilter(this);
}

void CaptionButton::syncWindowObserver() {
  if (m_kind != Kind::Maximize) return;
  QWidget* top = window();
  if (m_observedWindow == top) return;
  if (m_observedWindow) m_observedWindow->removeEventFilter(this);
  m_observedWindow = top;
  if (m_observedWindow && m_observedWindow != this) m_observedWindow->installEventFilter(this);
}

bool CaptionButton::event(QEvent* event) {
  const bool handled = QPushButton::event(event);
  if (event->type() == QEvent::ParentChange || event->type() == QEvent::Show) syncWindowObserver();
  return handled;
}

bool CaptionButton::eventFilter(QObject* object, QEvent* event) {
  if (m_kind == Kind::Maximize && object == m_observedWindow && event->type() == QEvent::WindowStateChange) {
    emit windowStateChanged();
    update();
  }
  return QPushButton::eventFilter(object, event);
}

void CaptionButton::paintEvent(QPaintEvent*) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  if (!isEnabled()) p.setOpacity(.42);
  auto& system = DesignSystem::instance();
  const bool hover = (underMouse() || isNativeCaptionHovered(this)) && isEnabled();
  if (hover || isDown())
    p.fillRect(rect(), system.color(m_kind == Kind::Close ? (isDown() ? design::Color::ClosePressed : design::Color::CloseHover)
                                                          : (isDown() ? design::Color::ButtonPressed : design::Color::ButtonHover)));
  p.setPen(QPen((hover || isDown()) && m_kind == Kind::Close ? Qt::white : system.color(design::Color::Text), 1.0));
  const QPointF center = QRectF(rect()).center();
  if (m_kind == Kind::Minimize) {
    p.drawLine(center + QPointF(-5, 0), center + QPointF(5, 0));
  } else if (m_kind == Kind::Close) {
    p.drawLine(center + QPointF(-4, -4), center + QPointF(4, 4));
    p.drawLine(center + QPointF(4, -4), center + QPointF(-4, 4));
  } else if (window() && window()->isMaximized()) {
    // Draw only the exposed back edges; an opaque erase rectangle would
    // leave a solid patch in the system-material title bar.
    p.drawLine(center + QPointF(-3, -5), center + QPointF(5, -5));
    p.drawLine(center + QPointF(5, -5), center + QPointF(5, 3));
    p.drawRect(QRectF(center + QPointF(-5, -3), QSizeF(8, 8)));
  } else {
    p.drawRect(QRectF(center + QPointF(-4.5, -4.5), QSizeF(9, 9)));
  }
}

}  // namespace uwf::ui

#include "moc_CaptionButton.cpp"
