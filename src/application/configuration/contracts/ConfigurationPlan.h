// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "application/configuration/contracts/ConfigurationChanges.h"
#include "application/overlay/contracts/OverlayMaintenance.h"
#include "application/overlay/contracts/OverlayPolicy.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "domain/uwf/model/UwfModel.h"

namespace uwf::app {
struct OverlayPolicyValidation;

enum class ConfigurationOperationKind {
  Staging,
  Filter,
  OverlayType,
  OverlaySize,
  WarningThreshold,
  CriticalThreshold,
  VolumeProtection,
  VolumeBinding,
  AddFileExclusion,
  RemoveFileExclusion,
  AddRegistryExclusion,
  RemoveRegistryExclusion,
  DomainPersistence,
  LicensePersistence,
  OverlayPassthrough,
  OverlayPersistent,
  OverlayReadOnlyMedia,
  ResetPersistentState,
  ProtectAllVolumes,
  UnprotectAllVolumes,
  OverlayStorage,
  Horm,
  FullCommit
};
struct ConfigurationOperation {
  ConfigurationOperationKind kind;
  std::string target{};
  bool operator==(const ConfigurationOperation&) const = default;
};
// Activation of the requested configuration, not the timing of every side
// effect (for example, preparing the overlay file while applying storage).
enum class ConfigurationActivationTiming { OnApply, WhenUwfStarts, AfterRestart, Mixed };
// The reviewed target is also the execution input. Storage never invents
// next-session exclusions independently of this plan.
struct ConfigurationPlan {
  core::PendingChanges changes;
  core::UwfSnapshot snapshot;
  // Include the unchanged saved list for dependency checks. nullopt means unobserved,
  // not empty; hasStagingChanges() separately determines whether to write.
  std::optional<FileStagingChanges> staging;
  // A saved list needs at least one of these next-session operations to
  // complete. Empty means the existing target already satisfies durability.
  std::vector<ConfigurationOperation> stagingCompletionAlternatives{};
  OverlayPolicyDelta overlayPolicy{};
  OverlayPolicySnapshot policySnapshot{};
  OverlayMaintenanceChanges maintenance{};
  std::optional<OverlayMaintenanceDetails> maintenanceSnapshot{};
  std::vector<core::VolumeInfo> physicalVolumes{};
  std::vector<std::string> autoAddedRegistryExclusions{};
  std::vector<std::string> autoRemovedRegistryExclusions{};
  void setOverlayObservations(OverlayPolicySnapshot policy, std::optional<OverlayMaintenanceSnapshot> maintenance);
  [[nodiscard]] ConfigurationChanges userConfigurationChanges() const;
  [[nodiscard]] bool hasStagingChanges() const { return staging && staging->count() != 0; }
  [[nodiscard]] core::OverlayConfig overlayBaseline() const;
  [[nodiscard]] std::optional<std::uint32_t> reviewedOverlayCapacity() const;
  [[nodiscard]] std::vector<ConfigurationOperation> operations() const;
  [[nodiscard]] std::string volumeDriveLetter(std::string_view target) const;
  [[nodiscard]] std::string displayFileExclusionPath(std::string_view target, std::string_view path) const;
  [[nodiscard]] ConfigurationActivationTiming activationTiming() const;
  [[nodiscard]] ConfigurationActivationTiming activationTiming(ConfigurationOperationKind operation) const;
  [[nodiscard]] bool requiresPolicyContext() const;
  [[nodiscard]] std::size_t count() const { return ConfigurationChanges{changes, overlayPolicy, maintenance}.count() + (staging ? staging->count() : 0); }
};
struct ConfigurationReviewInput {
  ConfigurationChanges changes{};
  core::UwfSnapshot snapshot{};
  OverlayPolicySnapshot policy{};
  std::optional<FileStagingChanges> staging{};
  std::optional<OverlayMaintenanceSnapshot> maintenanceSnapshot{};
  std::vector<core::VolumeInfo> physicalVolumes{};
};
struct MaintenanceValidationContext {
  const OverlayMaintenanceDetails* observed = nullptr;
  const OverlayPolicySession& current;
  core::IndividualCommitState runtime{};
};
// Single source of truth for preserving an unmodified Disk Passthrough=off
// baseline when enabling or disabling the filter while Current UWF is off
// (which otherwise enables Disk passthrough as a side effect).
[[nodiscard]] bool preservesDiskPassthroughOffOnFilterChange(const ConfigurationPlan& plan, const OverlayPolicySnapshot& baseline);
// The same successful-transition model drives validation, preview and final
// target checks; explicit flag intent follows all type/storage side effects.
[[nodiscard]] OverlayConfigurationTarget configurationOverlayTarget(const ConfigurationPlan& plan);
[[nodiscard]] OverlayConfigurationTarget configurationOverlayTarget(const ConfigurationPlan& plan, const OverlayPolicySnapshot& baseline);
[[nodiscard]] OverlayPolicyValidation validateOverlayPolicyPlan(const ConfigurationPlan& plan);
[[nodiscard]] OverlayPolicyValidation validateOverlayPolicyPlan(const ConfigurationPlan& plan, const OverlayPolicySnapshot& baseline);
// Shared by editor availability and executable-plan admission. Review retains
// invalid additions; execution must not invent a volume registration for them.
[[nodiscard]] std::string fileExclusionTargetRequirement();
[[nodiscard]] bool nextVolumeRegistrationExists(const core::SessionSnapshot& next, std::string_view target);
void validateFileExclusionTargets(const core::PendingChanges& changes, const core::SessionSnapshot& next, bool bulkProtectionPrecedes,
                                  const std::optional<OverlayMaintenanceDetails>& maintenanceSnapshot);
void validateFileStagingTarget(const ConfigurationPlan& plan);
// Count pending changes (including synthesized staging registry exclusions)
// without cloning the full UWF snapshot.
[[nodiscard]] std::size_t pendingConfigurationCount(const ConfigurationChanges& changes, const core::UwfSnapshot& snapshot,
                                                    std::optional<FileStagingChanges> staging = {}, const OverlayPolicySnapshot* policy = nullptr);
[[nodiscard]] ConfigurationPlan planConfiguration(core::PendingChanges changes, core::UwfSnapshot snapshot, std::optional<FileStagingChanges> staging = {},
                                                  const OverlayPolicySnapshot* policy = nullptr);
[[nodiscard]] ConfigurationPlan planApplicationConfiguration(ConfigurationReviewInput input);
// Review preserves contradictory drafts so the user can inspect and correct
// them. Execution and executable command rendering always validate the plan.
[[nodiscard]] ConfigurationPlan reviewApplicationConfiguration(ConfigurationReviewInput input);

void validateOverlayMaintenancePlan(const ConfigurationPlan& plan);
void validateOverlayMaintenancePlan(const ConfigurationPlan& plan, const MaintenanceValidationContext& context);

struct ConfigurationSettingsPhase {
  core::PendingChanges settings{};
  std::optional<FileStagingChanges> staging{};
  std::vector<ConfigurationOperation> stagingCompletionAlternatives{};
  bool bulkProtectionPrecedes = false;
  [[nodiscard]] std::vector<ConfigurationOperation> operations() const;
};
[[nodiscard]] std::vector<ConfigurationOperation> maintenanceOperations(const OverlayMaintenanceChanges& changes);
enum class OverlayPolicyPhaseOrder { BeforeSettings, AfterSettings, AfterFilterEnable };
struct ConfigurationOverlayPolicyPhase {
  OverlayPolicyDelta changes;
  OverlayPolicyPhaseOrder order = OverlayPolicyPhaseOrder::AfterSettings;
};
struct ConfigurationBulkProtectionPhase {
  bool enabled;
};
struct ConfigurationMaintenancePhase {
  OverlayMaintenanceChanges changes;
};
using ConfigurationPhase =
    std::variant<ConfigurationSettingsPhase, ConfigurationOverlayPolicyPhase, ConfigurationBulkProtectionPhase, ConfigurationMaintenancePhase>;
// Execution and executable script rendering share one phase order and validation.
[[nodiscard]] std::vector<ConfigurationPhase> configurationPhases(const ConfigurationPlan& plan);
}  // namespace uwf::app
