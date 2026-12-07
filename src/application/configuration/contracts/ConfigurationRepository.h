// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "application/configuration/contracts/ConfigurationActions.h"
#include "application/overlay/contracts/OverlayPolicy.h"

namespace uwf::app {
// Domain storage boundary. A prepared operation owns its worker dependencies.
// Implementations route semantic changes and retain authoritative command
// receipts. Unedited fields are observations, not implicit write intent.
class ConfigurationRepository {
 public:
  using SettingsWrite = std::function<ConfigurationApplyResult()>;
  virtual ~ConfigurationRepository() = default;
  // Published observations only. Execution admission must not refresh a provider.
  [[nodiscard]] virtual OverlayPolicySnapshot publishedOverlayPolicy() const = 0;
  [[nodiscard]] virtual SettingsWrite prepareSettings(const ConfigurationSettingsPhase& settings, const std::vector<core::VolumeRecord>& reviewedVolumes) = 0;
  [[nodiscard]] virtual ConfigurationApplyResult applyOverlayPolicy(const OverlayPolicyDelta& changes, const OverlayPolicySnapshot& baseline) = 0;
  virtual void completeWrite(const ConfigurationApplyResult&) {}
};
}  // namespace uwf::app
