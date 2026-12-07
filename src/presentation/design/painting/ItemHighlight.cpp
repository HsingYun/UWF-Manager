// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/design/painting/ItemHighlight.h"

#include <QEasingCurve>
#include <QEvent>
#include <QScopedValueRollback>
#include <QVariantAnimation>
#include <QWidget>
#include <utility>

#include "design/DesignTokens.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {

ItemHighlight::ItemHighlight(QWidget* viewport) : QObject(viewport), m_viewport(viewport) {
  setObjectName(QStringLiteral("designItemHighlight"));
  viewport->installEventFilter(this);
  connect(&DesignSystem::instance(), &DesignSystem::animationsEnabledChanged, this, [this](const bool enabled) {
    if (!enabled) stopAll(true);
  });
}

void ItemHighlight::stopAll(const bool repaintViewport) {
  if (m_items.isEmpty()) return;
  for (const auto& item : std::as_const(m_items)) {
    item.animation->stop();
    item.animation->deleteLater();
  }
  m_items.clear();
  if (repaintViewport && m_viewport) m_viewport->update();
}

qreal ItemHighlight::opacity(const QWidget* viewport, const std::uint64_t itemKey, const bool active) {
  if (!viewport || !DesignSystem::instance().animationsEnabled()) return active ? 1.0 : 0.0;
  auto* controller = viewport->findChild<ItemHighlight*>(QStringLiteral("designItemHighlight"), Qt::FindDirectChildrenOnly);
  if (!controller) controller = new ItemHighlight(const_cast<QWidget*>(viewport));
  auto found = controller->m_items.find(itemKey);
  if (found == controller->m_items.end()) {
    if (!active) return 0.0;
    auto* animation = new QVariantAnimation(controller);
    animation->setDuration(design::hoverDurationMs);
    QEasingCurve easing(QEasingCurve::BezierSpline);
    easing.addCubicBezierSegment(QPointF(0, 0), QPointF(.58, 1), QPointF(1, 1));
    animation->setEasingCurve(easing);
    connect(animation, &QVariantAnimation::valueChanged, controller, [controller] {
      if (!controller->m_suppressUpdate && controller->m_viewport) controller->m_viewport->update();
    });
    connect(animation, &QVariantAnimation::finished, controller, [controller, itemKey, animation] {
      const auto item = controller->m_items.find(itemKey);
      if (item != controller->m_items.end() && item->animation == animation && !item->active) {
        controller->m_items.erase(item);
        animation->deleteLater();
      }
    });
    found = controller->m_items.insert(itemKey, {animation, false});
  }
  auto& transition = found.value();
  if (transition.active != active) {
    const QScopedValueRollback<bool> suppress(controller->m_suppressUpdate, true);
    const qreal current = transition.animation->currentValue().toReal();
    transition.animation->stop();
    transition.active = active;
    transition.animation->setStartValue(current);
    transition.animation->setEndValue(active ? 1.0 : 0.0);
    transition.animation->start();
  }
  return transition.animation->currentValue().toReal();
}

bool ItemHighlight::eventFilter(QObject*, QEvent* event) {
  if (event->type() == QEvent::Hide) stopAll(false);
  return false;
}

}  // namespace uwf::ui
#include "moc_ItemHighlight.cpp"
