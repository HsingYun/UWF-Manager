// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <optional>

#include "domain/uwf/model/UwfModel.h"
#include "domain/uwf/policies/CommitPolicy.h"

namespace uwf::core {
// Known active HORM blocks configuration edits. Prechecks use published state;
// preparing or executing an operation never refreshes it implicitly. Individual
// commit admission separately depends on target protection and loaded ROM.
[[nodiscard]] constexpr bool hormAllowsChanges(const std::optional<bool> hormEnabled) { return hormEnabled != true; }

// Ordinary setters update the SYSTEM configuration hive. Filter and HORM
// transitions have their own persistence paths and must not inherit this gate.
enum class ConfigurationWrite { Ordinary, Threshold };
enum class ConfigurationWriteRestriction { None, HormActive, RomVolatile, RomCommitUnavailable, RomUnverifiable, Unknown };
[[nodiscard]] constexpr bool isRomConfigurationRestriction(const ConfigurationWriteRestriction reason) noexcept {
  return reason == ConfigurationWriteRestriction::RomVolatile || reason == ConfigurationWriteRestriction::RomCommitUnavailable ||
         reason == ConfigurationWriteRestriction::RomUnverifiable;
}
struct ConfigurationModeState {
  std::optional<bool> filterEnabled;
  std::optional<bool> systemVolumeProtected;
  IndividualCommitState runtime;
};
// Shared dispatch/planning gate for configuration writes: known HORM/ROM
// restrictions always block, and Unknown blocks Ordinary SYSTEM-hive writes
// whenever the Current filter is known active (keeping driver-committed
// Thresholds open so standalone threshold edits remain available).
[[nodiscard]] constexpr bool configurationWriteBlocked(const ConfigurationModeState& state, const ConfigurationWriteRestriction restriction,
                                                       const ConfigurationWrite operation = ConfigurationWrite::Ordinary) noexcept {
  if (restriction == ConfigurationWriteRestriction::None) return false;
  if (restriction == ConfigurationWriteRestriction::Unknown) return operation == ConfigurationWrite::Ordinary && state.filterEnabled == true;
  return true;
}
// Admission for a new host registry mutation, before it is performed. FullCommit
// makes future writes direct; it never proves historical overlay data durable.
// RequiresCommit means writes need UWF commit; callers use exclusionsBypassWrites()
// on evaluateCommitRuntimeMode(state.runtime) before trusting exclusions to bypass writes.
enum class RegistryWriteDisposition { Direct, RequiresCommit, HormActive, ReadOnlyMediaActive, Unknown };
[[nodiscard]] constexpr RegistryWriteDisposition registryWriteDisposition(const ConfigurationModeState& state) {
  if (state.filterEnabled == false || state.systemVolumeProtected == false) return RegistryWriteDisposition::Direct;
  if (state.filterEnabled != true || !state.runtime.hormEnabled) return RegistryWriteDisposition::Unknown;
  const auto mode = evaluateCommitRuntimeMode(state.runtime);
  if (mode == CommitRuntimeMode::FullCommitActive) return RegistryWriteDisposition::Direct;
  if (state.systemVolumeProtected != true) return RegistryWriteDisposition::Unknown;
  switch (mode) {
    case CommitRuntimeMode::HormActive:
      return RegistryWriteDisposition::HormActive;
    case CommitRuntimeMode::Normal:
    case CommitRuntimeMode::OverlayFlagsUnsupported:
      return RegistryWriteDisposition::RequiresCommit;
    case CommitRuntimeMode::ReadOnlyMediaActive:
      return RegistryWriteDisposition::ReadOnlyMediaActive;
    case CommitRuntimeMode::FullCommitActive:
    case CommitRuntimeMode::Unknown:
      return RegistryWriteDisposition::Unknown;
  }
  return RegistryWriteDisposition::Unknown;
}
[[nodiscard]] constexpr ConfigurationWriteRestriction configurationWriteRestriction(const ConfigurationModeState& state,
                                                                                    const ConfigurationWrite operation = ConfigurationWrite::Ordinary) {
  if (state.runtime.hormEnabled == true) return ConfigurationWriteRestriction::HormActive;
  if (state.filterEnabled == false || state.systemVolumeProtected == false) return ConfigurationWriteRestriction::None;
  if (!state.filterEnabled) return ConfigurationWriteRestriction::Unknown;
  // New threshold values reach the same direct hive as other settings;
  // the subsequent commitRegKeyValue succeeds on an unprotected hive.
  switch (evaluateCommitRuntimeMode(state.runtime)) {
    case CommitRuntimeMode::Normal:
    case CommitRuntimeMode::FullCommitActive:
      return ConfigurationWriteRestriction::None;
    case CommitRuntimeMode::OverlayFlagsUnsupported:
      // Threshold setters commit through the driver (which enforces ROM at
      // dispatch); ordinary SYSTEM-hive setters return success into the
      // volatile overlay when hidden ROM is active on a protected system volume.
      if (operation == ConfigurationWrite::Threshold) return ConfigurationWriteRestriction::None;
      return state.systemVolumeProtected == true ? ConfigurationWriteRestriction::RomUnverifiable : ConfigurationWriteRestriction::Unknown;
    case CommitRuntimeMode::HormActive:
      return ConfigurationWriteRestriction::HormActive;
    case CommitRuntimeMode::ReadOnlyMediaActive:
      if (!state.systemVolumeProtected) return ConfigurationWriteRestriction::Unknown;
      return operation == ConfigurationWrite::Threshold ? ConfigurationWriteRestriction::RomCommitUnavailable : ConfigurationWriteRestriction::RomVolatile;
    case CommitRuntimeMode::Unknown:
      return ConfigurationWriteRestriction::Unknown;
  }
  return ConfigurationWriteRestriction::Unknown;
}
[[nodiscard]] constexpr const char* configurationWriteReason(const ConfigurationWriteRestriction reason) {
  switch (reason) {
    case ConfigurationWriteRestriction::None:
      return "";
    case ConfigurationWriteRestriction::HormActive:
      return "UWF settings cannot be changed while HORM is active.";
    case ConfigurationWriteRestriction::RomVolatile:
      return "Read-only ROM cannot persist ordinary UWF settings on the protected system volume. Disable UWF and restart before changing them.";
    case ConfigurationWriteRestriction::RomCommitUnavailable:
      return "Threshold changes require a registry commit, which is unavailable in read-only ROM.";
    case ConfigurationWriteRestriction::RomUnverifiable:
      return "Read-Only Media mode cannot be verified on this host, so ordinary UWF settings may not persist on the protected system volume. Disable UWF and "
             "restart before changing them.";
    case ConfigurationWriteRestriction::Unknown:
      return "Configuration persistence could not be confirmed. Refresh the system state before changing this setting.";
  }
  return "";
}
[[nodiscard]] inline ConfigurationModeState configurationModeState(const UwfSnapshot& snapshot) {
  return {snapshot.current.filter.enabled,
          snapshot.runtime.systemVolumeProtected,
          {snapshot.runtime.hormEnabled, snapshot.runtime.currentOverlayFlags, snapshot.runtime.romDisposition, snapshot.runtime.fullCommit,
           snapshot.current.overlay.type}};
}
}  // namespace uwf::core
