// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

#include "domain/uwf/contracts/AllVolumeProtection.h"
#include "domain/uwf/contracts/Requests.h"
#include "domain/uwf/contracts/UwfStateFacts.h"
#include "domain/uwf/policies/CommitPolicy.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"

namespace uwf::compat {

[[nodiscard]] core::IndividualCommitState individualCommitState(const UwfStateFacts& state);
[[nodiscard]] std::optional<bool> fileManagementExcluded(const VolumeStateFacts& volume, std::string_view path);
[[nodiscard]] std::optional<bool> registryManagementExcluded(const SessionStateFacts& session, std::string_view key);

[[nodiscard]] inline std::optional<core::ConfigurationWrite> configurationWrite(const Request& request) {
  return std::visit(
      [](const auto& operation) -> std::optional<core::ConfigurationWrite> {
        using T = std::decay_t<decltype(operation)>;
        if constexpr (std::is_same_v<T, SetVolume> || std::is_same_v<T, AddVolume> || std::is_same_v<T, RemoveVolume> || std::is_same_v<T, ProtectAll> ||
                      std::is_same_v<T, UnprotectAll> || std::is_same_v<T, EditFileExclusion> || std::is_same_v<T, EditRegistryExclusion>)
          return core::ConfigurationWrite::Ordinary;
        else if constexpr (std::is_same_v<T, SetBoolean>) {
          if (operation.property == BooleanProperty::PersistDomainSecretKey || operation.property == BooleanProperty::PersistTscal)
            return core::ConfigurationWrite::Ordinary;
        } else if constexpr (std::is_same_v<T, SetNumber>) {
          if (operation.property == NumberProperty::WarningThreshold || operation.property == NumberProperty::CriticalThreshold)
            return core::ConfigurationWrite::Threshold;
          if (operation.property == NumberProperty::ResetPersistentStateSavedMode) return core::ConfigurationWrite::Ordinary;
        }
        return {};
      },
      request);
}

[[nodiscard]] inline core::ConfigurationModeState configurationModeState(const UwfStateFacts& state) {
  std::optional<bool> protectedSystem;
  if (state.systemVolumeId) protectedSystem = volumeProtection(state.current, *state.systemVolumeId);
  return {state.current.filterEnabled, protectedSystem, individualCommitState(state)};
}

[[nodiscard]] bool isOverlayUsageSampleUnconfirmed(const UwfStateFacts& facts, const OverlayUsage& usage) noexcept;
// Next missing Current-session fact needed by isOverlayUsageSampleUnconfirmed for
// this sample (nullopt for normal nonzero-available samples or inactive filters).
[[nodiscard]] std::optional<Request> nextOverlayUsageValidationFact(const UwfStateFacts& facts, const OverlayUsage& usage);
[[nodiscard]] Failure unconfirmedOverlayUsageFailure();

// Resolve a canonical volume in the published Next inventory. Confirmed absence is unprotected.
[[nodiscard]] AllVolumeProtectionEntry projectNextVolumeProtection(const UwfStateFacts& state, const std::string& volume);
// Project the published physical protection scope or complete Next registration
// scope without reading a provider or changing shared state.
[[nodiscard]] AllVolumeProtectionObservation projectAllVolumeProtection(const UwfStateFacts& state, bool protect);

}  // namespace uwf::compat
