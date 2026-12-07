// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/design/controls/ControlAnimation.h"

#include <QAbstractButton>
#include <QAction>
#include <QComboBox>
#include <QEasingCurve>
#include <QEvent>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QToolButton>
#include <QVariantAnimation>
#include <QWidget>

#include "design/DesignTokens.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {

QEasingCurve hoverEasing() {
  QEasingCurve easing(QEasingCurve::BezierSpline);
  easing.addCubicBezierSegment(QPointF(0, 0), QPointF(.58, 1), QPointF(1, 1));
  return easing;
}

QEasingCurve busyEasing() {
  QEasingCurve easing(QEasingCurve::BezierSpline);
  easing.addCubicBezierSegment(QPointF(.42, 0), QPointF(.58, 1), QPointF(1, 1));
  return easing;
}

bool hasVisiblePopup(const QWidget* widget) {
  if (const auto* pushButton = qobject_cast<const QPushButton*>(widget)) {
    if (const auto* menu = pushButton->menu(); menu && menu->isVisible()) return true;
  } else if (const auto* toolButton = qobject_cast<const QToolButton*>(widget)) {
    if (const auto* menu = toolButton->menu(); menu && menu->isVisible()) return true;
    if (const auto* action = toolButton->defaultAction()) {
      if (const auto* menu = action->menu(); menu && menu->isVisible()) return true;
    }
  }
  return isFieldExpanded(widget);
}

class ProgressAnimation final : public QObject {
  Q_OBJECT
 public:
  explicit ProgressAnimation(QProgressBar* progress)
      : QObject(progress),
        m_progress(progress),
        m_busy(new QVariantAnimation(this)),
        m_value(new QVariantAnimation(this)),
        m_valueActual(progress->value()),
        m_lastValue(progress->value()),
        m_minimum(progress->minimum()),
        m_maximum(progress->maximum()) {
    setObjectName(QStringLiteral("designProgressAnimation"));
    progress->installEventFilter(this);
    m_busy->setDuration(design::busyDurationMs);
    m_busy->setStartValue(0.0);
    m_busy->setEndValue(1.0);
    m_busy->setLoopCount(-1);
    m_busy->setEasingCurve(busyEasing());
    connect(m_busy, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
      m_busyPhase = value.toReal();
      if (!m_suppressUpdate) m_progress->update();
    });
    m_value->setDuration(design::progressDurationMs);
    m_value->setEasingCurve(QEasingCurve::Linear);
    connect(m_value, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
      m_valueActual = value.toReal();
      if (!m_suppressUpdate) m_progress->update();
    });
    connect(progress, &QProgressBar::valueChanged, this, [this](const int value) {
      const qreal before = m_valueActual;
      m_lastValue = value;
      m_value->stop();
      if (!DesignSystem::instance().animationsEnabled() || !m_progress->isVisible() || !m_progress->isEnabled() || value < m_progress->minimum() ||
          m_progress->maximum() <= m_progress->minimum()) {
        m_valueActual = value;
        m_progress->update();
      } else {
        m_value->setStartValue(before);
        m_value->setEndValue(static_cast<qreal>(value));
        m_value->start();
      }
    });
    connect(&DesignSystem::instance(), &DesignSystem::animationsEnabledChanged, this, [this](const bool enabled) {
      if (enabled) {
        syncState(true);
        return;
      }
      m_value->stop();
      m_busy->stop();
      m_valueActual = m_progress->value();
      m_lastValue = m_progress->value();
      m_progress->update();
    });
  }

  [[nodiscard]] qreal value() const { return m_valueActual; }
  [[nodiscard]] qreal busyPhase() const { return m_busyPhase; }

 protected:
  bool eventFilter(QObject* object, QEvent* event) override {
    if (object != m_progress) return false;
    const auto type = event->type();
    if (type == QEvent::Show || type == QEvent::Hide || type == QEvent::EnabledChange || type == QEvent::UpdateRequest)
      syncState(true);
    else if (type == QEvent::Paint)
      syncState(false);
    return false;
  }

 private:
  void syncState(const bool allowUpdate) {
    const QScopedValueRollback<bool> guard(m_suppressUpdate, !allowUpdate);
    const int currentValue = m_progress->value();
    if (!m_progress->isVisible() || !m_progress->isEnabled() || m_minimum != m_progress->minimum() || m_maximum != m_progress->maximum() ||
        m_lastValue != currentValue) {
      m_value->stop();
      m_valueActual = currentValue;
      m_lastValue = currentValue;
      m_minimum = m_progress->minimum();
      m_maximum = m_progress->maximum();
    }
    const bool running = DesignSystem::instance().animationsEnabled() && m_progress->isVisible() && m_progress->isEnabled() && m_progress->minimum() == 0 &&
                         m_progress->maximum() == 0;
    if (running && m_busy->state() != QAbstractAnimation::Running)
      m_busy->start();
    else if (!running)
      m_busy->stop();
  }

  QProgressBar* m_progress;
  QVariantAnimation* m_busy;
  QVariantAnimation* m_value;
  qreal m_valueActual = 0.0;
  qreal m_busyPhase = 0.0;
  int m_lastValue = 0;
  int m_minimum = 0;
  int m_maximum = 0;
  bool m_suppressUpdate = false;
};

ControlAnimation* findInteractive(const QWidget* widget) {
  return widget ? widget->findChild<ControlAnimation*>(QStringLiteral("designAnimation"), Qt::FindDirectChildrenOnly) : nullptr;
}

const ProgressAnimation* findProgress(const QProgressBar* progress) {
  return progress ? progress->findChild<ProgressAnimation*>(QStringLiteral("designProgressAnimation"), Qt::FindDirectChildrenOnly) : nullptr;
}

}  // namespace

void ControlAnimation::attach(QWidget* widget) {
  if (!widget) return;
  if (auto* progress = qobject_cast<QProgressBar*>(widget)) {
    if (!findProgress(progress)) new ProgressAnimation(progress);
    return;
  }
  if (!qobject_cast<QPushButton*>(widget) && !qobject_cast<QToolButton*>(widget) && !qobject_cast<QComboBox*>(widget)) return;
  if (!findInteractive(widget)) new ControlAnimation(widget);
}

ControlAnimation::ControlAnimation(QWidget* widget)
    : QObject(widget), m_widget(widget), m_hover(new QVariantAnimation(this)), m_press(new QVariantAnimation(this)) {
  setObjectName(QStringLiteral("designAnimation"));
  widget->setAttribute(Qt::WA_Hover);
  widget->installEventFilter(this);

  const auto easing = hoverEasing();
  m_hover->setDuration(design::hoverDurationMs);
  m_hover->setEasingCurve(easing);
  connect(m_hover, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
    m_hoverValue = value.toReal();
    if (!m_suppressUpdate) m_widget->update();
  });

  m_press->setDuration(design::hoverDurationMs);
  m_press->setEasingCurve(easing);
  connect(m_press, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
    m_pressValue = value.toReal();
    if (!m_suppressUpdate) m_widget->update();
  });

  if (auto* button = qobject_cast<QAbstractButton*>(widget)) {
    connect(button, &QAbstractButton::pressed, this, [this, button] {
      if (!hasVisiblePopup(button) && button->isDown()) setPressed(true);
    });
    connect(button, &QAbstractButton::released, this, [this] { setPressed(false); });
  }

  connect(&DesignSystem::instance(), &DesignSystem::animationsEnabledChanged, this, [this](const bool enabled) {
    if (enabled) return;
    m_hover->stop();
    m_press->stop();
    m_hoverValue = m_hoverTarget ? 1.0 : 0.0;
    m_pressValue = m_pressTarget ? 1.0 : 0.0;
    m_widget->update();
  });
}

ControlAnimation::States ControlAnimation::currentStates(const QWidget* widget) {
  const auto* anim = findInteractive(widget);
  return anim ? States{anim->m_hoverValue, anim->m_pressValue} : States{};
}

ControlAnimation::States ControlAnimation::states(const QWidget* widget, const bool hovered, const bool pressed) {
  if (!widget) return {hovered ? 1.0 : 0.0, pressed ? 1.0 : 0.0};
  auto* anim = findInteractive(widget);
  if (!anim) return {hovered ? 1.0 : 0.0, pressed ? 1.0 : 0.0};
  return {anim->sampleHover(hovered), anim->samplePress(pressed)};
}

qreal ControlAnimation::hover(const QWidget* widget, const bool hovered) {
  auto* anim = findInteractive(widget);
  return anim ? anim->sampleHover(hovered) : (hovered ? 1.0 : 0.0);
}

qreal ControlAnimation::press(const QWidget* widget, const bool pressed) {
  auto* anim = findInteractive(widget);
  return anim ? anim->samplePress(pressed) : (pressed ? 1.0 : 0.0);
}

qreal ControlAnimation::progressValue(const QProgressBar* progress) {
  if (!progress) return 0.0;
  const auto* anim = findProgress(progress);
  return anim ? anim->value() : static_cast<qreal>(progress->value());
}

qreal ControlAnimation::busyPhase(const QProgressBar* progress) {
  if (!progress) return 0.0;
  const auto* anim = findProgress(progress);
  return anim ? anim->busyPhase() : 0.0;
}

qreal ControlAnimation::sampleHover(const bool hovered) {
  if (!m_widget->isVisible() || !m_widget->isEnabled()) return hovered ? 1.0 : 0.0;
  const QScopedValueRollback<bool> suppress(m_suppressUpdate, true);
  if (!m_hoverSynced) {
    m_hoverSynced = true;
    m_hoverTarget = hovered;
    m_hoverValue = hovered ? 1.0 : 0.0;
    return m_hoverValue;
  }
  if (m_hoverTarget != hovered) setHovered(hovered);
  return m_hoverValue;
}

qreal ControlAnimation::samplePress(const bool pressed) {
  if (!m_widget->isVisible() || !m_widget->isEnabled()) return pressed ? 1.0 : 0.0;
  const QScopedValueRollback<bool> suppress(m_suppressUpdate, true);
  if (!m_pressSynced) {
    m_pressSynced = true;
    m_pressTarget = pressed;
    m_pressValue = pressed ? 1.0 : 0.0;
    return m_pressValue;
  }
  if (m_pressTarget != pressed) setPressed(pressed);
  return m_pressValue;
}

void ControlAnimation::setHovered(const bool hovered) {
  m_hoverSynced = true;
  if (m_hoverTarget == hovered) return;
  m_hoverTarget = hovered;
  m_hover->stop();
  if (!DesignSystem::instance().animationsEnabled() || !m_widget->isVisible()) {
    m_hoverValue = hovered ? 1.0 : 0.0;
    if (!m_suppressUpdate) m_widget->update();
    return;
  }
  m_hover->setStartValue(m_hoverValue);
  m_hover->setEndValue(hovered ? 1.0 : 0.0);
  m_hover->start();
}

void ControlAnimation::setPressed(const bool pressed) {
  m_pressSynced = true;
  if (m_pressTarget == pressed) return;
  m_pressTarget = pressed;
  m_press->stop();
  if (!DesignSystem::instance().animationsEnabled() || !m_widget->isVisible()) {
    m_pressValue = pressed ? 1.0 : 0.0;
    if (!m_suppressUpdate) m_widget->update();
    return;
  }
  m_press->setDuration(pressed ? design::pressDurationMs : design::hoverDurationMs);
  m_press->setStartValue(m_pressValue);
  m_press->setEndValue(pressed ? 1.0 : 0.0);
  m_press->start();
}

void ControlAnimation::reset() {
  m_hoverTarget = false;
  m_pressTarget = false;
  m_hoverSynced = false;
  m_pressSynced = false;
  m_hover->stop();
  m_press->stop();
  m_hoverValue = 0.0;
  m_pressValue = 0.0;
}

bool ControlAnimation::eventFilter(QObject* object, QEvent* event) {
  if (object != m_widget) return false;
  switch (event->type()) {
    case QEvent::Enter:
    case QEvent::HoverEnter:
      if (m_widget->isEnabled()) setHovered(true);
      break;
    case QEvent::Leave:
    case QEvent::HoverLeave:
      if (!hasVisiblePopup(m_widget)) setHovered(false);
      break;
    case QEvent::FocusOut:
      if (m_pressTarget || m_press->state() == QAbstractAnimation::Running) {
        m_pressTarget = false;
        m_press->stop();
        m_pressValue = 0.0;
        m_widget->update();
      }
      break;
    case QEvent::Hide:
    case QEvent::EnabledChange:
      if (!m_widget->isVisible() || !m_widget->isEnabled()) reset();
      break;
    default:
      break;
  }
  return false;
}

}  // namespace uwf::ui
#include "ControlAnimation.moc"
#include "moc_ControlAnimation.cpp"
