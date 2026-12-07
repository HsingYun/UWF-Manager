// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/overlay/hud/OverlayHudRenderer.h"

#include <QFontMetrics>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <format>
#include <string>

#include "presentation/views/overlay/usage/UsageBarGeometry.h"

namespace uwf::ui {
namespace {

QChar widestDigitGlyph(const QFontMetrics& metrics) {
  QChar widest(u'0');
  int maxAdvance = -1;
  for (char16_t digit = u'0'; digit <= u'9'; ++digit) {
    const QChar candidate(digit);
    const int advance = metrics.horizontalAdvance(candidate);
    if (advance > maxAdvance) {
      maxAdvance = advance;
      widest = candidate;
    }
  }
  return widest;
}

std::size_t decimalDigits(const uint64_t value) { return std::to_string(value).size(); }

}  // namespace

QFont overlayHudFont(const QFont& baseFont) {
  QFont hudFont = baseFont;
  hudFont.setWeight(QFont::DemiBold);
  hudFont.setFeature(QFont::Tag("tnum"), 1);
  return hudFont;
}

QString overlayUsageText(const core::OverlayRuntime& runtime) {
  const uint64_t totalMb = core::overlayTotalMb(runtime);
  if (totalMb == 0) return QStringLiteral("—");
  const double percent = static_cast<double>(runtime.currentConsumptionMb) * 100.0 / static_cast<double>(totalMb);
  return QString::fromStdString(std::format("{:.1f}% {}/{} MB", percent, runtime.currentConsumptionMb, totalMb));
}

int overlayUsagePreferredTextWidth(const QFont& font, const core::OverlayRuntime& runtime, const bool showUsage, const bool stale) {
  const QFontMetrics metrics(font);
  const QString actual = showUsage ? (stale ? QStringLiteral("~ ") : QString{}) + overlayUsageText(runtime) : QStringLiteral("—");
  int width = metrics.horizontalAdvance(actual);
  const uint64_t totalMb = core::overlayTotalMb(runtime);
  if (!showUsage || totalMb == 0) return width;

  const QChar widest = widestDigitGlyph(metrics);
  const uint64_t maxUsedMb = std::max<uint64_t>(totalMb, runtime.currentConsumptionMb);
  const std::size_t totalDigits = decimalDigits(totalMb);
  const std::size_t usedDigits = decimalDigits(maxUsedMb);
  std::size_t percentIntegerDigits = 3;  // Reserves 0.0% through 100.0%.
  if (static_cast<uint64_t>(runtime.currentConsumptionMb) > totalMb) {
    const double percent = static_cast<double>(runtime.currentConsumptionMb) * 100.0 / static_cast<double>(totalMb);
    percentIntegerDigits = std::max<std::size_t>(percentIntegerDigits, decimalDigits(static_cast<uint64_t>(percent)));
  }

  QString envelope;
  envelope.reserve(static_cast<qsizetype>(percentIntegerDigits + usedDigits + totalDigits + 10));
  if (stale) envelope += QStringLiteral("~ ");
  envelope += QString(static_cast<qsizetype>(percentIntegerDigits), widest);
  envelope += u'.';
  envelope += widest;
  envelope += QStringLiteral("% ");
  envelope += QString(static_cast<qsizetype>(usedDigits), widest);
  envelope += u'/';
  envelope += QString(static_cast<qsizetype>(totalDigits), widest);
  envelope += QStringLiteral(" MB");
  return std::max(width, metrics.horizontalAdvance(envelope));
}

void paintOverlayHud(QPainter& painter, const QRectF& bounds, const qreal radius, const QColor& surfaceColor, const OverlayHudPalette& colors,
                     const core::OverlayRuntime& runtime, const bool showUsage, const qreal wavePhase) {
  QPainterPath surfacePath;
  surfacePath.addRoundedRect(bounds, radius, radius);
  painter.fillPath(surfacePath, surfaceColor);

  const uint64_t totalMb = core::overlayTotalMb(runtime);
  if (showUsage && totalMb > 0 && runtime.currentConsumptionMb > 0) {
    if (static_cast<uint64_t>(runtime.currentConsumptionMb) >= totalMb) {
      painter.fillPath(surfacePath, colors.progressFill);
    } else {
      const qreal ratio = static_cast<qreal>(runtime.currentConsumptionMb) / static_cast<qreal>(totalMb);
      const qreal usedWidth = visibleUsedWidth(bounds.width() * ratio, bounds.width());
      const QPainterPath progressPath = waveProgressPath(bounds, usedWidth, wavePhase);
      painter.save();
      painter.setClipPath(surfacePath);
      painter.fillPath(progressPath, colors.progressFill);
      painter.restore();
    }
  }

  painter.setPen(QPen(colors.border, 1.0));
  painter.drawPath(surfacePath);
}

}  // namespace uwf::ui
