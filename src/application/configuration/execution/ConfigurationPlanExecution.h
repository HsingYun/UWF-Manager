// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <exception>
#include <functional>
#include <string_view>

#include "application/configuration/contracts/ConfigurationActions.h"

namespace uwf::app {
struct PreparedConfigurationPhase {
  ConfigurationPhase phase{};
  std::function<ConfigurationApplyResult(const OverlayPolicySnapshot&)> write{};
};
struct ConfigurationObservations {
  OverlayPolicySnapshot policy;
  std::optional<OverlayMaintenanceDetails> maintenance;
  [[nodiscard]] std::optional<OverlayMaintenanceSnapshot> takeMaintenance() && {
    if (!maintenance) return {};
    return OverlayMaintenanceSnapshot{std::move(*maintenance), std::move(policy)};
  }
};
// Log only exceptions converted into a result at this boundary. Failed results
// returned by a repository are already logged by their operation owner.
void logConfigurationException(std::string_view context, std::exception_ptr error, const ConfigurationApplyResult& result) noexcept;
// Admission checks published memory against the reviewed snapshot. Successful
// receipts supply later baselines; execution never refreshes the repository.
[[nodiscard]] ConfigurationApplyResult executeConfigurationPlan(const ConfigurationPlan& plan, const std::vector<PreparedConfigurationPhase>& phases,
                                                                ConfigurationObservations published,
                                                                const std::function<ConfigurationObservations(bool includeMaintenance)>& readPublished);
}  // namespace uwf::app
