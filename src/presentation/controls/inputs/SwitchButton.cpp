// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/inputs/SwitchButton.h"

#if QT_CONFIG(accessibility)
#include <QAccessible>
#include <QAccessibleWidget>
#endif
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QScopedValueRollback>
#include <algorithm>

#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {
void installSwitchAccessibility() {
#if QT_CONFIG(accessibility)
  static bool installed = false;
  if (installed) return;
  installed = true;
  QAccessible::installFactory([](const QString& classname, QObject* object) -> QAccessibleInterface* {
    if (classname != QLatin1String("uwf::ui::SwitchButton")) return nullptr;
    auto* toggle = qobject_cast<SwitchButton*>(object);
    if (!toggle) return nullptr;
    class SwitchButtonAccessible final : public QAccessibleWidget {
     public:
      explicit SwitchButtonAccessible(SwitchButton* button) : QAccessibleWidget(button, QAccessible::CheckBox) {}
      QString text(const QAccessible::Text type) const override {
        const auto* button = static_cast<const SwitchButton*>(widget());
        if (!button) return {};
        if (type == QAccessible::Name) {
          const QString base = QAccessibleWidget::text(type);
          return !base.isEmpty() ? base : button->text();
        }
        return QAccessibleWidget::text(type);
      }
      QAccessible::State state() const override {
        const auto* button = static_cast<const SwitchButton*>(widget());
        if (!button) return {};
        auto st = QAccessibleWidget::state();
        st.checkable = true;
        st.checked = button->isUnknown() || button->isChecked();
        st.checkStateMixed = button->isUnknown();
        st.pressed = button->isDown();
        return st;
      }
      QStringList actionNames() const override {
        const auto* button = static_cast<const SwitchButton*>(widget());
        if (!button) return {};
        QStringList names;
        if (button->isEnabled()) names << toggleAction() << pressAction();
        const QStringList baseActions = QAccessibleWidget::actionNames();
        for (const auto& name : baseActions)
          if (!names.contains(name)) names << name;
        return names;
      }
      void doAction(const QString& actionName) override {
        auto* button = static_cast<SwitchButton*>(widget());
        if (!button || !button->isEnabled()) return;
        if (actionName == toggleAction() || actionName == pressAction())
          button->click();
        else
          QAccessibleWidget::doAction(actionName);
      }
    };
    return new SwitchButtonAccessible(toggle);
  });
#endif
}
}  // namespace
SwitchButton::SwitchButton(QWidget* parent) : QAbstractButton(parent) {
  installSwitchAccessibility();
  setAttribute(Qt::WA_Hover);
  setCheckable(true);
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::StrongFocus);
  setFixedSize(SwitchButton::sizeHint());
  setFocusRadius(this, design::switchHeight / 2.0);
  m_position.setDuration(design::switchDurationMs);
  QEasingCurve easing(QEasingCurve::OutBack);
  easing.setOvershoot(1.1);
  m_position.setEasingCurve(easing);
  connect(&m_position, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
    m_checked = value.toReal();
    update();
  });

  connect(&DesignSystem::instance(), &DesignSystem::changed, this, qOverload<>(&QWidget::update));
  connect(&DesignSystem::instance(), &DesignSystem::animationsEnabledChanged, this, [this](const bool enabled) {
    if (!enabled) updatePosition(false);
  });
}
void SwitchButton::checkStateSet() {
  QAbstractButton::checkStateSet();
  if (!m_userChange) updatePosition(!signalsBlocked() && isVisible());
}
void SwitchButton::nextCheckState() {
  const QScopedValueRollback changing(m_userChange, true);
  QAbstractButton::nextCheckState();
  updatePosition(isVisible() && !signalsBlocked());
}
void SwitchButton::updatePosition(const bool animate) {
  const bool shouldAnimate = animate && isVisible() && isEnabled() && DesignSystem::instance().animationsEnabled();
  const qreal target = isChecked() ? 1.0 : 0.0;
  if (shouldAnimate && target == m_target && m_position.state() == QAbstractAnimation::Running) return;
  m_target = target;
  m_position.stop();
  if (!shouldAnimate || m_checked == target) {
    m_checked = target;
    update();
    return;
  }
  m_position.setStartValue(m_checked);
  m_position.setEndValue(target);
  m_position.start();
}
QSize SwitchButton::sizeHint() const { return {design::switchWidth, design::switchHeight}; }
void SwitchButton::setUnknown(const bool unknown) {
  if (m_unknown == unknown) return;
  m_unknown = unknown;
  update();
#if QT_CONFIG(accessibility)
  if (QAccessible::isActive()) {
    QAccessible::State changed;
    changed.checkStateMixed = true;
    changed.checked = true;
    QAccessibleStateChangeEvent event(this, changed);
    QAccessible::updateAccessibility(&event);
  }
#endif
}
void SwitchButton::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && isEnabled()) {
    m_pressPosition = event->position();
    m_dragOrigin = isChecked() ? 1.0 : 0.0;
    m_pointerActive = true;
  }
  QAbstractButton::mousePressEvent(event);
}
void SwitchButton::mouseMoveEvent(QMouseEvent* event) {
  if (!m_pointerActive || !isEnabled() || !(event->buttons() & Qt::LeftButton)) {
    QAbstractButton::mouseMoveEvent(event);
    return;
  }
  const qreal rawDelta = event->position().x() - m_pressPosition.x();
  const qreal delta = layoutDirection() == Qt::RightToLeft ? -rawDelta : rawDelta;
  if (!m_dragging && qAbs(delta) < 3) return;
  m_dragging = true;
  m_position.stop();
  const qreal raw = m_dragOrigin + delta / design::switchTravel;
  const qreal bounded = std::clamp(raw, 0.0, 1.0);
  m_checked = bounded < .15 ? bounded * .45 : bounded > .85 ? 1 - (1 - bounded) * .45 : bounded;
  if (raw < 0) m_checked = -std::min(.08, -raw * .15);
  if (raw > 1) m_checked = 1 + std::min(.08, (raw - 1) * .15);
  m_stretch = std::min(3.0, qAbs(delta) * .08);
  setDown(true);
  update();
  event->accept();
}
void SwitchButton::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) {
    QAbstractButton::mouseReleaseEvent(event);
    return;
  }
  m_pointerActive = false;
  if (!m_dragging) {
    QAbstractButton::mouseReleaseEvent(event);
    return;
  }
  const bool target = m_checked >= .5;
  const bool changed = target != isChecked();
  m_dragging = false;
  m_stretch = 0;
  // Clearing down before QAbstractButton::mouseReleaseEvent resets internal
  // d->pressed cleanly without triggering a second click/toggle cycle.
  setDown(false);
  QAbstractButton::mouseReleaseEvent(event);
  const QPointer<SwitchButton> self(this);
  m_userChange = true;
  setChecked(target);
  if (!self) return;
  m_userChange = false;
  updatePosition(isVisible() && !signalsBlocked());
  emit released();
  if (self && changed) emit clicked(isChecked());
  event->accept();
}
bool SwitchButton::event(QEvent* event) {
  const auto type = event->type();
  if (type == QEvent::HoverEnter || type == QEvent::HoverLeave) update();
  if (m_pointerActive && (type == QEvent::UngrabMouse || type == QEvent::Hide || (type == QEvent::EnabledChange && !isEnabled()))) {
    m_pointerActive = m_dragging = false;
    m_stretch = 0;
    setDown(false);
    updatePosition(false);
  } else if (type == QEvent::Hide) {
    updatePosition(false);
  }
  if (type == QEvent::EnabledChange) {
    setCursor(isEnabled() ? Qt::PointingHandCursor : Qt::ArrowCursor);
    // A disabled switch conveys the observed value, not an intermediate
    // animation frame that might resemble the opposite value.
    if (!isEnabled()) updatePosition(false);
  }
  return QAbstractButton::event(event);
}
void SwitchButton::paintEvent(QPaintEvent*) {
  using design::Color;
  auto& theme = DesignSystem::instance();
  QPainter painter(this);
  painter.setRenderHint(QPainter::Antialiasing);
  if (m_unknown) {
    paintControlShape(painter, rect(), height() / 2.0, !isEnabled() ? theme.color(Color::SurfaceSoft) : QColor(Qt::transparent),
                      theme.color(!isEnabled() ? Color::Line : Color::Faint));
    painter.setPen(QPen(theme.color(!isEnabled() ? Color::Faint : Color::Muted), 1.5, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(width() / 2.0 - 4, height() / 2.0), QPointF(width() / 2.0 + 4, height() / 2.0));
    return;
  }
  const bool on = m_checked >= .5;
  const auto ink = [&](const QColor& color) {
    if (!underMouse() || !isEnabled()) return color;
    return QColor(std::min(255, qRound(color.red() * 1.08)), std::min(255, qRound(color.green() * 1.08)), std::min(255, qRound(color.blue() * 1.08)),
                  color.alpha());
  };
  QColor track = isEnabled() ? DesignSystem::mix(theme.color(Color::SurfaceSoft), ink(theme.color(Color::Accent)), std::clamp(m_checked, 0.0, 1.0))
                             : theme.color(on ? Color::Line : Color::SurfaceSoft);
  auto border = ink(theme.color(isEnabled() ? on ? Color::Accent : Color::Faint : Color::Line));
  auto thumbColor = ink(theme.color(isEnabled() ? on ? Color::AccentText : m_offThumbColor : on ? Color::Surface : Color::Line));
  if (!isEnabled()) {
    if (on) {
      constexpr qreal disabledTrackTint = .22;
      track = DesignSystem::mix(theme.color(Color::Surface), theme.color(Color::Accent), disabledTrackTint);
      border = Qt::transparent;
    }
    thumbColor = theme.color(on ? Color::Accent : Color::Faint);
    constexpr float disabledOnThumbOpacity = .85F, disabledOffThumbOpacity = .6F;
    thumbColor.setAlphaF(on ? disabledOnThumbOpacity : disabledOffThumbOpacity);
  }
  paintControlShape(painter, rect(), height() / 2.0, track, border);
  painter.setPen(Qt::NoPen);
  painter.setBrush(thumbColor);
  const qreal thumb = height() - 2.0 * design::switchOffset;
  const qreal travel = width() - 2.0 * design::switchOffset - thumb;
  const qreal visualChecked = layoutDirection() == Qt::RightToLeft ? 1.0 - m_checked : m_checked;
  painter.drawEllipse(QRectF(design::switchOffset + travel * visualChecked - m_stretch / 2, (height() - thumb) / 2.0, thumb + m_stretch, thumb));
}
}  // namespace uwf::ui
#include "moc_SwitchButton.cpp"
