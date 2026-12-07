// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include "application/diagnostics/contracts/DiagnosticReportTypes.h"
#include "application/diagnostics/contracts/SystemInformationSource.h"
#include "application/enhanced/contracts/EnhancedModeStatus.h"
#include "application/overlay/contracts/OverlayUsage.h"
#include "application/uwf/contracts/UwfCapability.h"
#include "domain/uwf/model/UwfModel.h"

namespace uwf::app {
struct DiagnosticCaptureInput {
  std::optional<UwfCapability> capability{};
  const core::UwfSnapshot* snapshot = nullptr;
  const EnhancedModeStatus* enhancedMode = nullptr;
  bool compatibilityMode = false;
  const OverlayUsageState* liveUsage = nullptr;
  std::optional<QString> refreshFailure{};
};

class DiagnosticReportService final {
 public:
  using LogReader = std::function<std::vector<std::string>(std::size_t, std::size_t)>;
  explicit DiagnosticReportService(const SystemInformationSource& source, LogReader logReader = {});
  [[nodiscard]] static DiagnosticReportContext capture(const DiagnosticCaptureInput& input);
  [[nodiscard]] DiagnosticReportData collect(const DiagnosticReportContext& context, std::stop_token stop = {}) const;

 private:
  const SystemInformationSource& m_source;
  LogReader m_logReader;
};
}  // namespace uwf::app
