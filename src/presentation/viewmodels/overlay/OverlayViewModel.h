// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QObject>
#include <QTimer>
#include <memory>
#include <optional>
#include <string>

#include "application/overlay/contracts/OverlayUsage.h"
#include "presentation/viewmodels/common/AsyncTask.h"
#include "presentation/viewmodels/common/PresentationTiming.h"

namespace uwf::presentation {
[[nodiscard]] QString overlayUsageToolTip(const app::OverlayUsageState& state);
class OverlayViewModel final : public QObject {
  Q_OBJECT
 public:
  explicit OverlayViewModel(std::shared_ptr<app::OverlayUsageReader> reader, std::chrono::milliseconds refreshInterval = timing::kOverlayUsageRefreshInterval);
  void applySnapshot(const core::UwfSnapshot& snapshot, bool usageSampled = true, const std::optional<std::string>& usageError = std::nullopt);
  void refreshUsage();
  // Triggers an immediate usage read, or schedules one follow-up read when a
  // read is already in flight so post-write changes are reflected immediately.
  void requestFreshUsage();
  [[nodiscard]] bool refreshing() const { return m_read.isRunning(); }
  [[nodiscard]] const app::OverlayUsageState& usage() const { return m_usage; }
 signals:
  void usageChanged(const uwf::app::OverlayUsageState& state);
  void availabilityChanged();

 private:
  void publishUsageState(const app::OverlayUsageState& state, bool usageSampled = true);
  std::shared_ptr<app::OverlayUsageReader> m_reader;
  AsyncTask m_read;
  app::OverlayUsageState m_usage{app::OverlayUsageUnavailable{}};
  QTimer m_usageTimer;
  bool m_hasCommittedSnapshot = false;
  bool m_usageRefreshFailed = false;
  bool m_refreshQueued = false;
  core::OverlayConfig m_currentConfig;
};
}  // namespace uwf::presentation
