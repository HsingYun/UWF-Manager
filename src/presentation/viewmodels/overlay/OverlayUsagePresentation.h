// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QDateTime>
#include <QLocale>
#include <QtMath>
#include <cstdint>

#include "application/overlay/contracts/OverlayUsage.h"
#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {
[[nodiscard]] inline QString formatOverlayUsagePercent(const std::uint32_t usedMb, const std::uint64_t totalMb) {
  if (totalMb == 0) return QStringLiteral("—");
  const QLocale numbers;
  const double percentage = static_cast<double>(usedMb) * 100.0 / static_cast<double>(totalMb);
  return numbers.toString(qRound(percentage)) + u'%';
}
[[nodiscard]] inline QString formatOverlayUsageValue(const std::uint32_t usedMb, const std::uint64_t totalMb) {
  if (totalMb == 0) return QStringLiteral("—");
  const QLocale numbers;
  return QStringLiteral("%1 / %2 MB").arg(numbers.toString(usedMb), numbers.toString(static_cast<qulonglong>(totalMb)));
}
[[nodiscard]] inline QString formatOverlayUsageTimestamp(const QDateTime& time) {
  return QLocale::c().toString(time.toLocalTime(), QStringLiteral("yyyy/MM/dd HH:mm"));
}
[[nodiscard]] inline QString overlayUsageFreshnessText(const app::OverlayUsageState& state) {
  const auto& observation = app::overlayUsageObservation(state);
  if (std::holds_alternative<app::OverlayUsageDisabled>(state) && !observation.error) return {};
  if (!observation.lastSuccess)
    return observation.error ? PresentationText::tr("Overlay usage refresh failed.\n%1").arg(QString::fromStdString(*observation.error)) : QString{};
  const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(observation.lastSuccess->time_since_epoch()).count();
  const auto time = formatOverlayUsageTimestamp(QDateTime::fromMSecsSinceEpoch(milliseconds));
  if (!observation.error) return PresentationText::tr("Last successful overlay usage observation: %1").arg(time);
  return PresentationText::tr("Overlay usage refresh failed. Showing the last successful observation from %1.\n%2")
      .arg(time, QString::fromStdString(*observation.error));
}
}  // namespace uwf::presentation
