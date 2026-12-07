// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/inputs/IconActionButton.h"

#include <QPainter>
#include <algorithm>

#include "presentation/design/controls/ControlAnimation.h"
#include "presentation/design/controls/ControlShape.h"
#include "presentation/design/painting/IconPainting.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {
constexpr int kButtonSide = 26;
constexpr int kIconSide = 15;
}  // namespace

IconActionButton::IconActionButton(const Tone tone, QWidget* parent) : QPushButton(parent), m_tone(tone) {
  setFixedSize(kButtonSide, kButtonSide);
  setIconSize({kIconSide, kIconSide});
  setCursor(Qt::PointingHandCursor);
  if (m_tone == Tone::Quiet) {
    setButtonRole(this, ButtonRole::Quiet);
    syncQuietIconColor();
  } else {
    setAutoDefault(true);
    setFocusPolicy(Qt::StrongFocus);
  }
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, qOverload<>(&QWidget::update));
}

void IconActionButton::setIndicatorVisible(const bool visible) {
  if (m_indicatorVisible == visible) return;
  m_indicatorVisible = visible;
  if (m_tone == Tone::Quiet) syncQuietIconColor();
  update();
}

void IconActionButton::syncQuietIconColor() { setButtonIconColorRole(this, m_indicatorVisible ? design::Color::Accent : design::Color::Muted); }

void IconActionButton::paintEvent(QPaintEvent* event) {
  using design::Color;
  const auto& colors = DesignSystem::instance();
  if (m_tone == Tone::Quiet) {
    QPushButton::paintEvent(event);
    if (!m_indicatorVisible) return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled()) painter.setOpacity(painter.opacity() * .42);
    painter.setPen(Qt::NoPen);
    painter.setBrush(colors.color(Color::Accent));
    const qreal x = layoutDirection() == Qt::RightToLeft ? 2.0 : width() - 7.0;
    painter.drawEllipse(QRectF(x, 2, 5, 5));
    return;
  }
  QPainter painter(this);
  const bool warning = m_tone == Tone::Restriction;
  qreal emphasis = 0.0;
  if (isEnabled()) {
    const auto states = ControlAnimation::states(this, underMouse(), isDown());
    emphasis = std::max(states.hover, states.press);
  }
  auto fill = colors.color(warning ? Color::WarningBg : Color::Selected);
  fill.setAlpha(qRound(fill.alpha() * emphasis));
  auto border = colors.color(Color::Warning);
  constexpr qreal warningBorderOpacity = .25;
  border.setAlpha(warning ? qRound(border.alpha() * warningBorderOpacity * emphasis) : 0);
  constexpr int hoverRadius = 4;
  paintControlShape(painter, rect(), hoverRadius, fill, border);
  const auto ink = warning ? colors.color(Color::Warning) : DesignSystem::mix(colors.color(Color::Faint), colors.color(Color::Accent), emphasis);
  if (!isEnabled()) painter.setOpacity(.42);
  const auto iconBounds = QRectF((width() - iconSize().width()) / 2.0, (height() - iconSize().height()) / 2.0 + verticalAlignmentOffset(this),
                                 iconSize().width(), iconSize().height());
  paintIcon(painter, icon(), iconBounds, ink);
}

}  // namespace uwf::ui

#include "moc_IconActionButton.cpp"
