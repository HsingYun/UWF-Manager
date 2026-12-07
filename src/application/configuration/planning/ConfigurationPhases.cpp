// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <algorithm>
#include <stdexcept>
#include <utility>

#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/overlay/HormEligibility.h"
#include "application/overlay/contracts/MaintenanceValidation.h"
#include "application/overlay/policy/OverlayPolicyConstraints.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/OverlayPolicy.h"
#include "domain/uwf/policies/UwfConstraints.h"

namespace uwf::app {
namespace {
[[noreturn]] void reject(OverlayProperty node, const char* message) {
  throw OverlayPolicyError({.origin = OverlayPolicyFailureOrigin::Policy,
                            .kind = OperationFailureKind::InvalidArgument,
                            .node = node,
                            .operation = "PlanConfiguration",
                            .message = message});
}
template <typename T>
const T& requireObserved(const PolicyObservation<T>& field, OverlayProperty node) {
  if (const auto* value = field.valuePtr()) return *value;
  if (const auto* failure = field.failure()) throw OverlayPolicyError(*failure);
  reject(node, "Required overlay baseline has not been observed");
}
core::OverlayConfig observedOverlay(const ConfigurationPlan& plan, const OverlayPolicySnapshot& policy) {
  auto overlay = plan.snapshot.next.overlay;
  if (const auto* type = policy.next.overlayType.valuePtr()) overlay.type = core::overlayTypeFromValue(*type);
  if (plan.maintenance.storageVolume) overlay.maximumSizeMb = plan.reviewedOverlayCapacity().value_or(overlay.maximumSizeMb);
  return overlay;
}
core::ConfigurationModeState reviewedMode(const ConfigurationPlan& plan) {
  if (plan.snapshot.uwfAvailable) return plan.policySnapshot.configurationModeState(plan.snapshot);
  core::ConfigurationModeState mode;
  mode.filterEnabled = plan.policySnapshot.current.filterEnabled.observedValue();
  if (plan.maintenanceSnapshot) {
    mode.systemVolumeProtected = plan.maintenanceSnapshot->systemVolumeProtected;
    mode.runtime = plan.maintenanceSnapshot->runtimeState();
  }
  mode.runtime = plan.policySnapshot.currentCommitState(mode.runtime);
  return mode;
}
bool filterChangeRequested(const ConfigurationPlan& plan) {
  return plan.changes.setFilterEnabled && (!plan.snapshot.uwfAvailable || *plan.changes.setFilterEnabled != plan.snapshot.next.filter.enabled);
}
}  // namespace

std::optional<std::uint32_t> ConfigurationPlan::reviewedOverlayCapacity() const {
  if (snapshot.uwfAvailable) return snapshot.next.overlay.maximumSizeMb;
  return maintenanceSnapshot ? maintenanceSnapshot->storage.maximumOverlaySize : std::nullopt;
}
core::OverlayConfig ConfigurationPlan::overlayBaseline() const { return observedOverlay(*this, policySnapshot); }
bool preservesDiskPassthroughOffOnFilterChange(const ConfigurationPlan& plan, const OverlayPolicySnapshot& baseline) {
  return baseline.transportAvailable && filterChangeRequested(plan) && baseline.current.filterEnabled.observedValue() != true &&
         !plan.maintenance.storageVolume && (!plan.changes.setOverlay.type || *plan.changes.setOverlay.type == core::OverlayType::Disk) &&
         !plan.overlayPolicy.passthrough.has_value() && core::overlayTypeFromValue(baseline.next.overlayType.observedValue()) == core::OverlayType::Disk &&
         baseline.next.flags.observedValue() && !baseline.next.flags.observedValue()->passthrough();
}
OverlayConfigurationTarget configurationOverlayTarget(const ConfigurationPlan& plan) { return configurationOverlayTarget(plan, plan.policySnapshot); }
OverlayConfigurationTarget configurationOverlayTarget(const ConfigurationPlan& plan, const OverlayPolicySnapshot& baseline) {
  auto overlay = observedOverlay(plan, baseline);
  auto type = overlay.type;
  auto flags = baseline.next.flags.observedValue();
  std::uint32_t flagMask = 0;
  if (plan.maintenance.storageVolume) {
    flagMask |= core::overlayStorageFlagMask(type);
    if (flags) flags->raw = core::overlayFlagsAfterStorage(type, flags->raw);
    type = core::OverlayType::Disk;
  }
  if (plan.changes.setOverlay.type) {
    flagMask |= core::overlayTypeFlagMask(type, *plan.changes.setOverlay.type);
    if (flags) flags->raw = core::overlayFlagsAfterTypeChange(type, *plan.changes.setOverlay.type, flags->raw);
    type = *plan.changes.setOverlay.type;
  }
  if (flags) flags->raw = plan.overlayPolicy.applyFlags(flags->raw);
  flagMask |= plan.overlayPolicy.flagMask();
  if (preservesDiskPassthroughOffOnFilterChange(plan, baseline)) {
    flagMask |= OverlayFlags::Passthrough;
    if (flags) flags->raw &= ~OverlayFlags::Passthrough;
  }
  overlay.type = type;
  if (plan.changes.setOverlay.maximumSizeMb) overlay.maximumSizeMb = *plan.changes.setOverlay.maximumSizeMb;
  if (plan.changes.setOverlay.warningThresholdMb) overlay.warningThresholdMb = *plan.changes.setOverlay.warningThresholdMb;
  if (plan.changes.setOverlay.criticalThresholdMb) overlay.criticalThresholdMb = *plan.changes.setOverlay.criticalThresholdMb;
  const auto reset =
      plan.overlayPolicy.reset ? std::optional{static_cast<std::int64_t>(*plan.overlayPolicy.reset)} : baseline.resetPersistentState.observedValue();
  // Targeting Disk (via type change or swapfile storage) requires observing
  // Next.OverlayFlags so any active Read-Only Media bit is cleared beforehand;
  // SetOverlayType(Disk) preserves ROM, and the driver forces RAM on boot when
  // ROM remains set. Switching Disk -> RAM clears Disk-only flags and stays safe
  // when OverlayFlags is unsupported.
  const bool allowUnsupportedFlags = flagMask != 0 && type == core::OverlayType::RAM && !plan.maintenance.storageVolume && plan.overlayPolicy.flagMask() == 0 &&
                                     !preservesDiskPassthroughOffOnFilterChange(plan, baseline);
  return {overlay, flags, reset, flagMask, allowUnsupportedFlags};
}

OverlayPolicyValidation validateOverlayPolicyPlan(const ConfigurationPlan& plan) { return validateOverlayPolicyPlan(plan, plan.policySnapshot); }
OverlayPolicyValidation validateOverlayPolicyPlan(const ConfigurationPlan& plan, const OverlayPolicySnapshot& baseline) {
  if (!plan.requiresPolicyContext()) return {};
  return validateOverlayPolicyTarget(baseline, configurationOverlayTarget(plan, baseline), plan.overlayPolicy,
                                     plan.changes.setOverlay.touchesTypeOrSize() || plan.maintenance.storageVolume.has_value());
}

std::vector<ConfigurationPhase> configurationPhases(const ConfigurationPlan& plan) {
  // Validate the whole batch before staging preparation or any filter-enabling phase.
  validateOverlayMaintenancePlan(plan);
  const auto mode = reviewedMode(plan);
  for (const auto& operation : plan.operations()) {
    using Kind = ConfigurationOperationKind;
    std::optional<core::ConfigurationWrite> write;
    switch (operation.kind) {
      case Kind::VolumeProtection:
      case Kind::VolumeBinding:
      case Kind::ProtectAllVolumes:
      case Kind::UnprotectAllVolumes:
      case Kind::AddFileExclusion:
      case Kind::RemoveFileExclusion:
      case Kind::AddRegistryExclusion:
      case Kind::RemoveRegistryExclusion:
      case Kind::DomainPersistence:
      case Kind::LicensePersistence:
        write = core::ConfigurationWrite::Ordinary;
        break;
      case Kind::WarningThreshold:
      case Kind::CriticalThreshold:
        write = core::ConfigurationWrite::Threshold;
        break;
      default:
        break;
    }
    if (!write) continue;
    const auto restriction = core::configurationWriteRestriction(mode, *write);
    if (core::configurationWriteBlocked(mode, restriction, *write)) {
      const auto code = restriction == core::ConfigurationWriteRestriction::Unknown ? std::errc::resource_unavailable_try_again : std::errc::permission_denied;
      throw OperationError(std::make_error_code(code), core::configurationWriteReason(restriction));
    }
  }
  core::validateOverlayTarget(plan.overlayBaseline(), plan.changes.setOverlay);
  validateFileExclusionTargets(plan.changes, plan.snapshot.next, plan.maintenance.allVolumesProtected == true, plan.maintenanceSnapshot);
  validateFileStagingTarget(plan);
  const auto& delta = plan.overlayPolicy;
  const auto& baseline = plan.policySnapshot;
  const auto target = configurationOverlayTarget(plan, baseline);
  // Creating disk overlay storage does not apply the explicit type/size 1024 MB
  // floor; enforce its 1..kDiskOverlayMaxSizeMb contract here while
  // validateOverlayTarget above enforces explicit type/size edits.
  if (plan.maintenance.storageVolume && !core::validDiskStorageSizeMb(target.overlay.maximumSizeMb))
    throw std::invalid_argument("Disk overlay storage requires a capacity between 1 MB and 2147483647 MB");
  std::vector<ConfigurationPhase> phases;
  auto settings = plan.changes;
  core::PendingChanges volumes;
  if (plan.maintenance.allVolumesProtected) {
    // Bulk intent establishes registration/protection first. Explicit per-volume
    // targets are exceptions applied afterwards, even when equal to the baseline.
    volumes.volumeProtect = std::exchange(settings.volumeProtect, {});
    volumes.volumeBindings = std::exchange(settings.volumeBindings, {});
    volumes.addFileExclusions = std::exchange(settings.addFileExclusions, {});
    volumes.removeFileExclusions = std::exchange(settings.removeFileExclusions, {});
  }
  const auto appendBulkAndVolumes = [&] {
    if (plan.maintenance.allVolumesProtected) phases.emplace_back(ConfigurationBulkProtectionPhase{*plan.maintenance.allVolumesProtected});
    if (!volumes.empty())
      phases.emplace_back(ConfigurationSettingsPhase{.settings = volumes, .bulkProtectionPrecedes = plan.maintenance.allVolumesProtected == true});
  };
  const auto appendSettings = [&] {
    if (!settings.empty() || plan.hasStagingChanges())
      phases.emplace_back(ConfigurationSettingsPhase{.settings = settings,
                                                     .staging = plan.hasStagingChanges() ? plan.staging : std::nullopt,
                                                     .stagingCompletionAlternatives = plan.stagingCompletionAlternatives});
  };
  const auto appendDeferredFilterEnable = [&](const bool deferred) {
    if (!deferred) return;
    core::PendingChanges filterEnable;
    filterEnable.setFilterEnabled = true;
    phases.emplace_back(ConfigurationSettingsPhase{.settings = std::move(filterEnable)});
  };
  const auto appendRemainingMaintenance = [&] {
    if (plan.maintenance.hormEnabled || plan.maintenance.fullCommit)
      phases.emplace_back(ConfigurationMaintenancePhase{{.hormEnabled = plan.maintenance.hormEnabled, .fullCommit = plan.maintenance.fullCommit}});
  };
  if (!plan.requiresPolicyContext()) {
    const bool deferFilterEnable = settings.setFilterEnabled == true && plan.maintenance.allVolumesProtected.has_value();
    if (deferFilterEnable) settings.setFilterEnabled.reset();
    appendSettings();
    appendBulkAndVolumes();
    appendDeferredFilterEnable(deferFilterEnable);
    appendRemainingMaintenance();
    return phases;
  }
  validateOverlayPolicyPlan(plan, baseline).requireValid();
  OverlayPolicyDelta before;
  OverlayPolicyDelta after = delta;
  if (plan.changes.setOverlay.type || plan.maintenance.storageVolume) {
    const auto initialType = requireObserved(baseline.next.overlayType, OverlayProperty::NextOverlayType);
    const auto targetType = static_cast<std::int64_t>(target.overlay.type);
    const auto overlayType = core::overlayTypeFromValue(targetType);
    if (overlayType == core::OverlayType::Unknown) reject(OverlayProperty::NextOverlayType, "Unknown target overlay type");
    if ((targetType != initialType || plan.maintenance.storageVolume) && overlayType == core::OverlayType::Disk) {
      const auto initial = requireObserved(baseline.next.flags, OverlayProperty::NextOverlayFlags).raw;
      if ((initial & OverlayFlags::ReadOnlyMedia) != 0) {
        before.readOnlyMedia = false;
        after.readOnlyMedia.reset();
      }
    }
  }
  if (delta.reset == PersistentReset::Preserve && baseline.resetMode() == PersistentReset::Clear && settings.setFilterEnabled != false) {
    phases.emplace_back(ConfigurationOverlayPolicyPhase{{.reset = PersistentReset::Preserve}, OverlayPolicyPhaseOrder::BeforeSettings});
    after.reset.reset();
  }
  if (!before.empty()) phases.emplace_back(ConfigurationOverlayPolicyPhase{before, OverlayPolicyPhaseOrder::BeforeSettings});
  // Storage is a compound RAM -> host markers -> Disk transition. Prepare its
  // capacity first, retain a separate explicit type receipt, then apply flags.
  const auto explicitType = plan.maintenance.storageVolume ? std::exchange(settings.setOverlay.type, {}) : std::nullopt;
  // Both enabling and disabling UWF while the filter is inactive force Disk
  // Passthrough on. Isolate FilterEnable/FilterDisable into its own phase
  // immediately followed by Passthrough=off restoration so a failing sibling
  // setting cannot leave Passthrough enabled.
  const bool filterEnableForcesDiskPassthrough =
      settings.setFilterEnabled == true && baseline.current.filterEnabled.observedValue() != true && target.overlay.type == core::OverlayType::Disk;
  const bool preservesPassthroughOff = preservesDiskPassthroughOffOnFilterChange(plan, baseline);
  const bool filterDisableOnExistingDisk = settings.setFilterEnabled == false && baseline.current.filterEnabled.observedValue() != true &&
                                           !plan.maintenance.storageVolume &&
                                           (!plan.changes.setOverlay.type || *plan.changes.setOverlay.type == core::OverlayType::Disk) &&
                                           core::overlayTypeFromValue(baseline.next.overlayType.observedValue()) == core::OverlayType::Disk;
  const bool isolateFilterDisablePassthrough = filterDisableOnExistingDisk && (preservesPassthroughOff || after.passthrough == false);
  OverlayPolicyDelta postFilter;
  if (filterEnableForcesDiskPassthrough && (after.passthrough == false || preservesPassthroughOff)) {
    postFilter.passthrough = false;
    after.passthrough.reset();
  }
  const bool deferFilterEnable = settings.setFilterEnabled == true && (plan.maintenance.storageVolume.has_value() || !after.empty() || !postFilter.empty() ||
                                                                       plan.maintenance.allVolumesProtected.has_value());
  if (deferFilterEnable || isolateFilterDisablePassthrough) settings.setFilterEnabled.reset();
  if (isolateFilterDisablePassthrough) {
    after.passthrough.reset();
    core::PendingChanges filterDisable;
    filterDisable.setFilterEnabled = false;
    phases.emplace_back(ConfigurationSettingsPhase{.settings = std::move(filterDisable)});
    phases.emplace_back(ConfigurationOverlayPolicyPhase{{.passthrough = false}, OverlayPolicyPhaseOrder::AfterSettings});
  }
  appendSettings();
  if (plan.maintenance.storageVolume) {
    appendBulkAndVolumes();
    phases.emplace_back(ConfigurationMaintenancePhase{{.storageVolume = plan.maintenance.storageVolume}});
    if (explicitType) {
      core::PendingChanges typeConfirmation;
      typeConfirmation.setOverlay.type = explicitType;
      phases.emplace_back(ConfigurationSettingsPhase{.settings = typeConfirmation});
    }
  }
  if (!after.empty()) phases.emplace_back(ConfigurationOverlayPolicyPhase{after});
  if (!plan.maintenance.storageVolume) appendBulkAndVolumes();
  appendDeferredFilterEnable(deferFilterEnable);
  if (!postFilter.empty()) phases.emplace_back(ConfigurationOverlayPolicyPhase{postFilter, OverlayPolicyPhaseOrder::AfterFilterEnable});
  appendRemainingMaintenance();
  return phases;
}

void validateOverlayMaintenancePlan(const ConfigurationPlan& plan) {
  validateOverlayMaintenancePlan(plan,
                                 {plan.maintenanceSnapshot ? &*plan.maintenanceSnapshot : nullptr, plan.policySnapshot.current, reviewedMode(plan).runtime});
}
void validateOverlayMaintenancePlan(const ConfigurationPlan& plan, const MaintenanceValidationContext& context) {
  const auto& changes = plan.maintenance;
  const auto& current = context.current;
  const auto& runtime = context.runtime;
  const auto invalid = [](const MaintenanceValidationIssue issue) { throw MaintenanceValidationError(issue); };
  if (runtime.hormEnabled == true && (changes.storageVolume || changes.fullCommit || changes.allVolumesProtected || !plan.changes.empty() ||
                                      !plan.overlayPolicy.empty() || plan.hasStagingChanges()))
    throw MaintenanceValidationError(MaintenancePlanIssue::HormActive, std::errc::permission_denied);
  if (changes.empty()) return;
  if (changes.hormEnabled == true &&
      (changes.allVolumesProtected == false || std::ranges::any_of(plan.changes.volumeProtect, [](const auto& entry) { return !entry.second; })))
    invalid(MaintenancePlanIssue::UnprotectAndHormConflict);
  if (changes.fullCommit && changes.hormEnabled == true) invalid(MaintenancePlanIssue::FullCommitAndHormConflict);
  if (changes.storageVolume && changes.hormEnabled == true) invalid(MaintenancePlanIssue::StorageAndHormConflict);
  if (changes.storageVolume && changes.fullCommit) invalid(MaintenancePlanIssue::StorageAndFullCommitConflict);
  if (changes.storageVolume && changes.storageVolume->isEmpty()) invalid(MaintenancePlanIssue::StorageVolumeRequired);
  if (changes.storageVolume && plan.changes.setOverlay.type == core::OverlayType::RAM) invalid(MaintenancePlanIssue::StorageAndRamConflict);
  const bool filterChanged = filterChangeRequested(plan);
  if (changes.fullCommit && filterChanged) invalid(MaintenancePlanIssue::FullCommitAndFilterChangeConflict);
  if (changes.hormEnabled == true && runtime.hormEnabled != true && filterChanged) invalid(MaintenancePlanIssue::HormAndFilterChangeConflict);
  if (changes.fullCommit && runtime.romDisposition && *runtime.romDisposition != 0 && (*runtime.romDisposition & compat::disposition::fullCommit) == 0) {
    if ((*runtime.romDisposition & compat::disposition::horm) != 0) invalid(MaintenancePlanIssue::FullCommitRequiresHormDisabled);
    if ((*runtime.romDisposition & compat::disposition::filterChange) != 0) invalid(MaintenancePlanIssue::FullCommitFilterChange);
    invalid(MaintenancePlanIssue::FullCommitRequiresReadOnlyMedia);
  }
  if (!context.observed) return;
  const auto& state = *context.observed;
  if (changes.allVolumesProtected && !(*changes.allVolumesProtected ? state.capabilities.protectAll : state.capabilities.unprotectAll).canAttempt())
    invalid(MaintenancePlanIssue::BatchProtectionUnsupported);
  if (changes.storageVolume) {
    if (!state.capabilities.swap.canAttempt()) invalid(MaintenancePlanIssue::StorageUnsupported);
    if (current.filterEnabled.observedValue() == true) invalid(MaintenancePlanIssue::StorageRequiresFilterDisabled);
  }
  if (changes.fullCommit) {
    if (!state.capabilities.fullCommit.canAttempt()) invalid(MaintenancePlanIssue::FullCommitUnsupported);
    if (current.filterEnabled.observedValue() == false || runtime.overlayFlags.hasBit(core::OverlayFlags::ReadOnlyMedia) == false)
      invalid(MaintenancePlanIssue::FullCommitRequiresReadOnlyMedia);
  }
  if (changes.hormEnabled) {
    const auto eligibility = evaluateHormEligibility(state, current, runtime, *changes.hormEnabled);
    if (!eligibility.allowed()) invalid(eligibility.issue);
  }
}
}  // namespace uwf::app
