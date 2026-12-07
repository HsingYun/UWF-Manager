// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/controls/feedback/SegmentedBar.h"

#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <utility>

#include "presentation/design/theme/DesignSystem.h"

namespace uwf::ui {
namespace {
constexpr int kBarHeight = 9;
}

SegmentedBar::SegmentedBar(QWidget* parent) : QWidget(parent) {
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  connect(&DesignSystem::instance(), &DesignSystem::changed, this, qOverload<>(&QWidget::update));
}

void SegmentedBar::setData(const uint32_t current, const uint32_t warning, const uint32_t critical, const uint64_t total, const design::Color fillRole) {
  m_current = current;
  m_warning = warning;
  m_critical = critical;
  m_total = total;
  m_fillRole = fillRole;
  update();
}

QSize SegmentedBar::sizeHint() const {
  const auto margins = contentsMargins();
  return {240 + margins.left() + margins.right(), kBarHeight + margins.top() + margins.bottom()};
}
QSize SegmentedBar::minimumSizeHint() const {
  const auto margins = contentsMargins();
  return {160 + margins.left() + margins.right(), kBarHeight + margins.top() + margins.bottom()};
}

void SegmentedBar::paintEvent(QPaintEvent*) {
  QPainter p(this);
  // Floating-point geometry preserves subpixel antialiasing for the fill and markers.
  p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
  if (!isEnabled()) p.setOpacity(.42);

  const auto& system = DesignSystem::instance();
  const QColor cUsed = system.color(m_fillRole);
  const QColor cWarn = system.color(design::Color::Warning);
  const QColor cCrit = system.color(design::Color::Danger);
  const QColor cTotal = system.color(design::Color::Line);

  const QRect bounds = contentsRect();
  if (bounds.isEmpty()) return;
  const bool rtl = layoutDirection() == Qt::RightToLeft;
  const qreal trackTop = bounds.top() + (bounds.height() - 5.0) / 2.0;
  const QRectF bar(bounds.left(), trackTop, bounds.width(), 5.0);
  QPainterPath path;
  path.addRoundedRect(bar, 2.5, 2.5);
  p.fillPath(path, cTotal);
  const auto total = std::max(m_total, uint64_t{1});
  const auto position = [&](const uint32_t value) { return static_cast<qreal>(std::min<uint64_t>(value, total)) / static_cast<qreal>(total) * bar.width(); };
  p.save();
  p.setClipPath(path, Qt::IntersectClip);
  if (m_total > 0 && m_current > 0) {
    const qreal fillWidth = std::max(1.0, position(m_current));
    const qreal fillLeft = rtl ? bar.right() - fillWidth : bar.left();
    p.fillRect(QRectF(fillLeft, bar.top(), fillWidth, bar.height()), cUsed);
  }
  p.restore();
  p.setPen(Qt::NoPen);
  const qreal markerTop = bounds.top() + (bounds.height() - kBarHeight) / 2.0;
  const qreal maxOffset = std::max(0.0, bar.width() - 2.0);
  for (const auto& [value, ink] : {std::pair{m_warning, cWarn}, std::pair{m_critical, cCrit}}) {
    if (value == 0 || value > m_total) continue;
    p.setBrush(ink);
    const qreal offset = std::clamp(position(value), 0.0, maxOffset);
    const qreal markerX = rtl ? bar.right() - offset - 2.0 : bar.left() + offset;
    p.drawRoundedRect(QRectF(markerX, markerTop, 2.0, kBarHeight), 1.0, 1.0);
  }
}

}  // namespace uwf::ui

#include "moc_SegmentedBar.cpp"
