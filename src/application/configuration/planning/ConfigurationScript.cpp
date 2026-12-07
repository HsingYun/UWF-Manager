// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/planning/ConfigurationScript.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <type_traits>
#include <utility>

#include "application/configuration/commands/UwfmgrCommandCodec.h"
#include "application/localization/ApplicationText.h"
#include "application/paths/PathPolicy.h"
#include "domain/uwf/contracts/Types.h"
#include "domain/uwf/policies/OverlayPolicy.h"
#include "domain/uwf/policies/UwfConstraints.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/paths/DriveLetter.h"
#include "foundation/text/StringUtil.h"

namespace uwf::app {
namespace {
UwfmgrCommand makeCommand(const UwfmgrKind kind, std::vector<std::string> arguments = {}) {
  UwfmgrCommand command;
  command.kind = kind;
  command.args = std::move(arguments);
  return command;
}

std::vector<UwfmgrCommand> renderOverlayChanges(const core::OverlayConfig& baseline, const core::OverlayConfigDelta& changes) {
  std::vector<UwfmgrCommand> commands;
  for (const auto& step : core::planOverlayWrites(baseline, changes)) {
    switch (step.field) {
      case core::OverlayField::Type:
        commands.push_back(makeCommand(UwfmgrKind::OverlaySetType, {*changes.type == core::OverlayType::RAM ? "RAM" : "Disk"}));
        break;
      case core::OverlayField::MaximumSize:
        commands.push_back(makeCommand(UwfmgrKind::OverlaySetSize, {std::to_string(*changes.maximumSizeMb)}));
        break;
      case core::OverlayField::WarningThreshold:
        commands.push_back(makeCommand(UwfmgrKind::OverlaySetWarningThreshold, {std::to_string(*changes.warningThresholdMb)}));
        break;
      case core::OverlayField::CriticalThreshold:
        commands.push_back(makeCommand(UwfmgrKind::OverlaySetCriticalThreshold, {std::to_string(*changes.criticalThresholdMb)}));
        break;
    }
    commands.back().requiresPrevious = step.requiresPrevious;
  }
  return commands;
}

core::OverlayConfigDelta writableObservedOverlay(const core::OverlayConfig& overlay) {
  core::OverlayConfigDelta result;
  result.warningThresholdMb = overlay.warningThresholdMb;
  result.criticalThresholdMb = overlay.criticalThresholdMb;
  if (core::validOverlayTarget(overlay.type, overlay.maximumSizeMb)) {
    result.type = overlay.type;
    result.maximumSizeMb = overlay.maximumSizeMb;
  }
  return result;
}

std::pair<UwfmgrKind, std::string> commandTarget(const UwfmgrCommand& command) {
  auto kind = command.kind;
  if (kind == UwfmgrKind::FilterDisable) kind = UwfmgrKind::FilterEnable;
  if (kind == UwfmgrKind::VolumeUnprotect) kind = UwfmgrKind::VolumeProtect;
  if (kind == UwfmgrKind::FileRemoveExclusion) kind = UwfmgrKind::FileAddExclusion;
  if (kind == UwfmgrKind::RegistryRemoveExclusion) kind = UwfmgrKind::RegistryAddExclusion;

  std::string argument = command.args.empty() ? std::string{} : command.args.front();
  switch (kind) {
    case UwfmgrKind::VolumeProtect:
      if (const auto identity = compat::parseVolumeId(argument))
        argument = *identity;
      else
        argument = drive::normalize(argument);
      break;
    case UwfmgrKind::FileAddExclusion:
    case UwfmgrKind::RegistryAddExclusion:
      // These targets identify original management-list entries. Canonical
      // object names would merge distinct hive spellings/trailing separators.
      argument = toLowerAscii(argument);
      break;
    default:
      argument.clear();
      break;
  }
  return {kind, std::move(argument)};
}

struct FileVolumeAddress {
  std::string text;
  bool isGuid = false;
};

std::optional<std::string> volumeOwnerId(const ConfigurationPlan& plan, const std::string& target) {
  if (const auto id = compat::parseVolumeId(target)) return id;
  const auto letter = drive::normalize(target);
  if (letter.empty()) return std::nullopt;
  std::optional<std::string> owner;
  bool conflicted = false;
  const auto observe = [&](const std::optional<std::string>& candidate) {
    if (!candidate) return;
    if (!owner)
      owner = *candidate;
    else if (*owner != *candidate)
      conflicted = true;
  };
  for (const auto* session : {&plan.snapshot.next, &plan.snapshot.current}) {
    if (const auto* record = core::findVolumeConfiguration(*session, letter)) observe(compat::parseVolumeId(record->volumeName));
  }
  if (plan.maintenanceSnapshot && plan.maintenanceSnapshot->storage.volumes) {
    for (const auto& physical : *plan.maintenanceSnapshot->storage.volumes) {
      if (drive::normalize(physical.driveLetter.toStdString()) == letter) observe(compat::parseVolumeId(physical.id.toStdString()));
    }
  }
  for (const auto& physical : plan.physicalVolumes) {
    if (drive::normalize(physical.driveLetter) == letter) observe(compat::parseVolumeId(physical.volumeName));
  }
  if (plan.staging) {
    for (const auto& [mountedLetter, volumeId] : plan.staging->volumeIdentities) {
      if (drive::normalize(mountedLetter.toStdString()) == letter) observe(compat::parseVolumeId(volumeId));
    }
  }
  return conflicted ? std::nullopt : owner;
}

std::string volumeCommandAddress(const ConfigurationPlan& plan, const std::string& target) {
  if (const auto letter = plan.volumeDriveLetter(target); !letter.empty()) return letter;
  if (const auto identity = volumeOwnerId(plan, target)) return compat::volumePath(*identity);
  return target;
}

std::string recordDriveLetter(const ConfigurationPlan& plan, const core::VolumeRecord& volume) {
  if (const auto id = compat::parseVolumeId(volume.volumeName)) return plan.volumeDriveLetter(*id);
  return core::volumeMountDriveLetter(volume);
}

FileVolumeAddress fileVolumeAddress(const ConfigurationPlan& plan, const std::string& target) {
  if (const auto address = plan.volumeDriveLetter(target); !address.empty()) return {address, false};
  if (const auto identity = volumeOwnerId(plan, target)) {
    auto root = compat::volumePath(*identity);
    root.pop_back();
    return {std::move(root), true};
  }
  return {};
}
std::optional<std::string> fileCommandPath(const ConfigurationPlan& plan, const std::string& target, const std::string& path,
                                           const bool providerPattern = false) {
  const auto address = fileVolumeAddress(plan, target);
  if (address.text.empty()) return {};
  // A snapshot contains provider patterns, not addresses. Even an apparent
  // GUID path inside one is passed as the literal suffix of this owning volume.
  auto suffix = QString::fromStdString(path);
  auto argument = address.text + path;
  if (!providerPattern) {
    if (const auto supplied = paths::splitVolumeFilePath(suffix)) {
      suffix = supplied->relativePath;
      if (const auto id = compat::parseVolumeId(supplied->volume)) {
        if (volumeOwnerId(plan, target) != id) return {};
        argument = address.text + suffix.toStdString();
      } else if (!address.isGuid) {
        if (supplied->volume != address.text) return {};
        argument = path;
      } else if (!core::findVolumeConfiguration(plan.snapshot.next, target) && compat::parseVolumeId(target)) {
        argument = address.text + suffix.toStdString();
      } else {
        return {};
      }
    }
  }
  // UWF CLI file-exclusion paths require a non-empty volume-relative suffix
  // within the 260-character path buffer limit; an empty suffix addresses the
  // collection rather than a file-exclusion entry.
  constexpr qsizetype maximumNativeFileSuffixUnits = 260;
  if (suffix.isEmpty() || suffix.size() > maximumNativeFileSuffixUnits) return {};
  return argument;
}
bool bulkScopeExportable(const ConfigurationPlan& plan) {
  if (plan.maintenance.allVolumesProtected != false) return true;
  // Drive topology resolution may omit stale registrations from the ordinary
  // settings snapshot. Only the independent, complete Next scope can certify
  // the identities needed by an Unprotect all export (including an empty scope).
  return plan.maintenanceSnapshot && plan.maintenanceSnapshot->bulkProtection.unprotectAll.targetVolumes &&
         std::ranges::all_of(*plan.maintenanceSnapshot->bulkProtection.unprotectAll.targetVolumes,
                             [](const auto& volume) { return compat::parseVolumeId(volume.toStdString()).has_value(); });
}
void appendBulkCommands(const ConfigurationPlan& plan, const bool enabled, std::vector<UwfmgrCommand>& commands) {
  if (!bulkScopeExportable(plan)) return;
  if (enabled) {
    commands.push_back(makeCommand(UwfmgrKind::VolumeProtectAll));
  } else {
    // There is no native "unprotect all" command. Deduplicate by each exact
    // Next identity while exporting drive letters for mounted volumes and GUID
    // paths only for offline or letterless partitions.
    std::set<std::string> emitted;
    for (const auto& volume : *plan.maintenanceSnapshot->bulkProtection.unprotectAll.targetVolumes) {
      const auto identity = *compat::parseVolumeId(volume.toStdString());
      if (emitted.insert(identity).second) commands.push_back(makeCommand(UwfmgrKind::VolumeUnprotect, {volumeCommandAddress(plan, identity)}));
    }
  }
}
bool isCurrentSessionAction(const UwfmgrKind kind) {
  switch (kind) {
    case UwfmgrKind::FilterEnableHorm:
    case UwfmgrKind::FilterDisableHorm:
    case UwfmgrKind::OverlayCommit:
    case UwfmgrKind::OverlayResetPersistentState:
      return true;
    default:
      return false;
  }
}
void appendMaintenanceCommands(const ConfigurationPlan& plan, const OverlayMaintenanceChanges& changes, std::vector<UwfmgrCommand>& commands) {
  if (changes.storageVolume) {
    commands.push_back(makeCommand(UwfmgrKind::VolumeCreateSwapfile, {volumeCommandAddress(plan, changes.storageVolume->toStdString())}));
  }
  if (changes.hormEnabled) commands.push_back(makeCommand(*changes.hormEnabled ? UwfmgrKind::FilterEnableHorm : UwfmgrKind::FilterDisableHorm));
  if (changes.fullCommit) commands.push_back(makeCommand(UwfmgrKind::OverlayCommit));
}

std::vector<UwfmgrCommand> renderPendingChanges(const core::PendingChanges& c, const ConfigurationPlan& plan) {
  std::vector<UwfmgrCommand> out;

  // Disable upfront, but defer enabling until overlay, volume, and exclusion commands succeed.
  if (c.setFilterEnabled && !*c.setFilterEnabled) out.push_back(makeCommand(UwfmgrKind::FilterDisable));

  const auto overlay = renderOverlayChanges(plan.overlayBaseline(), c.setOverlay);
  out.insert(out.end(), overlay.begin(), overlay.end());

  for (const auto& [dl, want] : c.volumeProtect) {
    out.push_back(makeCommand(want ? UwfmgrKind::VolumeProtect : UwfmgrKind::VolumeUnprotect, {volumeCommandAddress(plan, dl)}));
  }
  // Volume binding has no CLI representation.

  for (const auto& [target, paths] : c.addFileExclusions)
    for (const auto& path : paths)
      if (const auto argument = fileCommandPath(plan, target, path)) out.push_back(makeCommand(UwfmgrKind::FileAddExclusion, {*argument}));
  for (const auto& [target, paths] : c.removeFileExclusions)
    for (const auto& path : paths)
      if (const auto argument = fileCommandPath(plan, target, path)) out.push_back(makeCommand(UwfmgrKind::FileRemoveExclusion, {*argument}));
  for (const auto& k : c.addRegistryExclusions) out.push_back(makeCommand(UwfmgrKind::RegistryAddExclusion, {k}));
  for (const auto& k : c.removeRegistryExclusions) out.push_back(makeCommand(UwfmgrKind::RegistryRemoveExclusion, {k}));

  if (c.setFilterEnabled && *c.setFilterEnabled) out.push_back(makeCommand(UwfmgrKind::FilterEnable));

  return out;
}

std::vector<UwfmgrCommand> renderPolicyChanges(const OverlayPolicyDelta& delta) {
  std::vector<UwfmgrCommand> commands;
  const auto add = [&](UwfmgrKind kind, std::optional<bool> value) {
    if (value) commands.push_back(makeCommand(kind, {*value ? "on" : "off"}));
  };
  add(UwfmgrKind::OverlaySetPassthrough, delta.passthrough);
  add(UwfmgrKind::OverlaySetPersistent, delta.persistent);
  add(UwfmgrKind::OverlaySetReadOnlyMedia, delta.readOnlyMedia);
  if (delta.reset) commands.push_back(makeCommand(UwfmgrKind::OverlayResetPersistentState, {*delta.reset == PersistentReset::Clear ? "on" : "off"}));
  return commands;
}
void chainConfigurationDependencies(const ConfigurationPlan& plan, std::vector<UwfmgrCommand>& commands) {
  // A script cannot recover structured errors. Stop the configuration command
  // chain after the first failing command whenever cross-command ordering or
  // filter-enable safety requires every predecessor to succeed (matching the
  // desktop executor's !journal.hasFailures() gate on FilterEnable).
  const bool createsFileTarget = std::ranges::any_of(plan.changes.addFileExclusions, [&](const auto& target) {
    return !target.second.empty() && !nextVolumeRegistrationExists(plan.snapshot.next, target.first);
  });
  const bool enablesFilter = std::ranges::any_of(commands, [](const auto& command) { return command.kind == UwfmgrKind::FilterEnable; });
  const bool createsSwapfile = std::ranges::any_of(commands, [](const auto& command) { return command.kind == UwfmgrKind::VolumeCreateSwapfile; });
  if (plan.policySnapshot.transportAvailable || !plan.overlayPolicy.empty() || createsFileTarget || !plan.maintenance.empty() || enablesFilter ||
      createsSwapfile)
    for (std::size_t index = 0; index < commands.size(); ++index) commands[index].requiresPrevious = index != 0;
}
std::vector<UwfmgrCommand> renderConfigurationPlan(const ConfigurationPlan& plan, const std::vector<ConfigurationPhase>& phases) {
  std::vector<UwfmgrCommand> commands;
  for (const auto& phase : phases) {
    std::visit(
        [&](const auto& payload) {
          using Payload = std::decay_t<decltype(payload)>;
          if constexpr (std::is_same_v<Payload, ConfigurationBulkProtectionPhase>) {
            appendBulkCommands(plan, payload.enabled, commands);
          } else if constexpr (std::is_same_v<Payload, ConfigurationSettingsPhase>) {
            const auto settings = renderPendingChanges(payload.settings, plan);
            commands.insert(commands.end(), settings.begin(), settings.end());
          } else if constexpr (std::is_same_v<Payload, ConfigurationOverlayPolicyPhase>) {
            const auto policy = renderPolicyChanges(payload.changes);
            commands.insert(commands.end(), policy.begin(), policy.end());
          } else if constexpr (std::is_same_v<Payload, ConfigurationMaintenancePhase>) {
            appendMaintenanceCommands(plan, payload.changes, commands);
          }
        },
        phase);
  }
  chainConfigurationDependencies(plan, commands);
  return commands;
}

std::optional<QString> observedConfiguredSwapfileVolume(const ConfigurationPlan& plan) {
  if (!plan.maintenanceSnapshot || plan.maintenanceSnapshot->storage.next.origin != OverlayStorageOrigin::ConfiguredMarker ||
      !plan.maintenanceSnapshot->storage.next.volumeId || plan.maintenanceSnapshot->storage.next.volumeId->isEmpty())
    return std::nullopt;
  return plan.maintenanceSnapshot->storage.next.volumeId;
}

struct PlannedConfigurationRender {
  std::vector<UwfmgrCommand> commands;
  bool omittedObservedOverlay = false;
};

struct BaselineVolumeFilter {
  bool hasBulkProtection = false;
  bool useExplicitBulkScope = false;
  std::set<std::string> bulkCoveredGuids;
  std::set<std::string> postBulkExplicitVolumes;

  [[nodiscard]] bool includes(const core::VolumeRecord& volume) const {
    if (!hasBulkProtection) return true;
    const auto id = compat::parseVolumeId(volume.volumeName);
    const auto address = core::volumeMountDriveLetter(volume);
    if ((id && postBulkExplicitVolumes.contains(*id)) || (!address.empty() && postBulkExplicitVolumes.contains(address))) return false;
    // Only omit a volume's baseline command when the confirmed bulk scope
    // explicitly includes its GUID. A drive letter alone does not establish
    // `volume protect all` eligibility (removable media, unsupported bus, or
    // driver eligibility exclusion can leave a mounted volume outside bulk coverage).
    return !useExplicitBulkScope || !id || !bulkCoveredGuids.contains(*id);
  }
};

BaselineVolumeFilter buildBaselineVolumeFilter(const ConfigurationPlan& plan) {
  BaselineVolumeFilter filter;
  filter.hasBulkProtection = plan.maintenance.allVolumesProtected.has_value();
  if (!filter.hasBulkProtection) return filter;
  if (plan.maintenanceSnapshot) {
    const bool enableBulk = *plan.maintenance.allVolumesProtected;
    const auto& scope =
        enableBulk ? plan.maintenanceSnapshot->bulkProtection.protectAll.targetVolumes : plan.maintenanceSnapshot->bulkProtection.unprotectAll.targetVolumes;
    if (scope && (enableBulk || bulkScopeExportable(plan))) {
      filter.useExplicitBulkScope = true;
      for (const auto& volume : *scope)
        if (const auto id = compat::parseVolumeId(volume.toStdString())) filter.bulkCoveredGuids.insert(*id);
    }
  }
  for (const auto& [target, want] : plan.changes.volumeProtect) {
    (void)want;
    if (const auto id = volumeOwnerId(plan, target)) filter.postBulkExplicitVolumes.insert(*id);
    if (const auto letter = plan.volumeDriveLetter(target); !letter.empty()) filter.postBulkExplicitVolumes.insert(letter);
  }
  return filter;
}

template <class Populate>
void appendMergedBlock(std::vector<UwfmgrCommand>& commands, Populate&& populate) {
  std::vector<UwfmgrCommand> block;
  std::map<std::pair<UwfmgrKind, std::string>, std::size_t> targets;
  const auto merge = [&](UwfmgrCommand command) {
    const auto [position, inserted] = targets.emplace(commandTarget(command), block.size());
    if (inserted)
      block.push_back(std::move(command));
    else
      block[position->second] = std::move(command);
  };
  populate(merge);
  commands.insert(commands.end(), std::make_move_iterator(block.begin()), std::make_move_iterator(block.end()));
}

void appendVolumeAndExclusionCommands(const ConfigurationPlan& plan, const BaselineVolumeFilter& volumeFilter, std::vector<UwfmgrCommand>& commands) {
  const auto emitVolume = [&](const auto& sink, const std::string& target, const bool protect) {
    sink(makeCommand(protect ? UwfmgrKind::VolumeProtect : UwfmgrKind::VolumeUnprotect, {volumeCommandAddress(plan, target)}));
  };
  appendMergedBlock(commands, [&](const auto& merge) {
    for (const auto& volume : plan.snapshot.next.volumes) {
      if (!volumeFilter.includes(volume)) continue;
      const auto address = recordDriveLetter(plan, volume);
      const auto id = compat::parseVolumeId(volume.volumeName);
      if (!address.empty() || id)
        merge(
            makeCommand(volume.isProtected ? UwfmgrKind::VolumeProtect : UwfmgrKind::VolumeUnprotect, {!address.empty() ? address : compat::volumePath(*id)}));
    }
    if (!volumeFilter.hasBulkProtection) {
      for (const auto& [target, want] : plan.changes.volumeProtect) emitVolume(merge, target, want);
    }
  });
  if (volumeFilter.hasBulkProtection) {
    appendBulkCommands(plan, *plan.maintenance.allVolumesProtected, commands);
    for (const auto& [target, want] : plan.changes.volumeProtect)
      emitVolume([&](UwfmgrCommand command) { commands.push_back(std::move(command)); }, target, want);
  }
  appendMergedBlock(commands, [&](const auto& merge) {
    for (const auto& [identity, paths] : plan.snapshot.next.fileExclusions)
      for (const auto& path : paths)
        if (const auto argument = fileCommandPath(plan, identity, path, true)) merge(makeCommand(UwfmgrKind::FileAddExclusion, {*argument}));
    for (const auto& [target, paths] : plan.changes.addFileExclusions)
      for (const auto& path : paths)
        if (const auto argument = fileCommandPath(plan, target, path)) merge(makeCommand(UwfmgrKind::FileAddExclusion, {*argument}));
    for (const auto& [target, paths] : plan.changes.removeFileExclusions)
      for (const auto& path : paths)
        if (const auto argument = fileCommandPath(plan, target, path)) merge(makeCommand(UwfmgrKind::FileRemoveExclusion, {*argument}));
  });
  appendMergedBlock(commands, [&](const auto& merge) {
    for (const auto& key : plan.snapshot.next.registryExclusions) merge(makeCommand(UwfmgrKind::RegistryAddExclusion, {key}));
    for (const auto& key : plan.changes.addRegistryExclusions) merge(makeCommand(UwfmgrKind::RegistryAddExclusion, {key}));
    for (const auto& key : plan.changes.removeRegistryExclusions) merge(makeCommand(UwfmgrKind::RegistryRemoveExclusion, {key}));
  });
}

PlannedConfigurationRender renderPlannedConfiguration(const ConfigurationPlan& plan, const std::vector<ConfigurationPhase>& phases) {
  const bool finalFilterEnable = plan.changes.setFilterEnabled.value_or(plan.snapshot.next.filter.enabled);
  const auto overlayBaseline = plan.overlayBaseline();
  const auto targetOverlay = configurationOverlayTarget(plan);
  // Step 2 renders explicit overlay type/size/threshold commands before Step 3's
  // swapfile creation (which independently switches sub-1024 RAM hosts to Disk).
  auto sessionOverlay = overlayBaseline;
  if (plan.changes.setOverlay.type) sessionOverlay.type = *plan.changes.setOverlay.type;
  if (plan.changes.setOverlay.maximumSizeMb) sessionOverlay.maximumSizeMb = *plan.changes.setOverlay.maximumSizeMb;
  if (plan.changes.setOverlay.warningThresholdMb) sessionOverlay.warningThresholdMb = *plan.changes.setOverlay.warningThresholdMb;
  if (plan.changes.setOverlay.criticalThresholdMb) sessionOverlay.criticalThresholdMb = *plan.changes.setOverlay.criticalThresholdMb;
  const bool omittedObservedOverlay = !core::validOverlayTarget(sessionOverlay.type, sessionOverlay.maximumSizeMb);
  const auto volumeFilter = buildBaselineVolumeFilter(plan);

  // Deterministic dependency order for target-configuration scripts
  // (applied while Current UWF is disabled):
  //   0. `filter disable` upfront when target disables UWF (never blocked by an
  //      offline swapfile volume or failing overlay/exclusion write), immediately
  //      followed by Disk `overlay set-passthrough off` when target wants it off
  //      (disabling UWF while Current UWF is off enables Passthrough on a Disk host)
  //   1. Pre-type cleanup (read-only-media off when entering Disk)
  //   2. Overlay size/type/thresholds (in baseline dependency order)
  //   3. Swapfile host creation (staged or observed ConfiguredMarker; creating
  //      storage resets Persistent and enables Passthrough, so it must precede
  //      final target overlay flags)
  //   4. Overlay flags (except Disk Passthrough=off when FilterEnable follows;
  //      also re-applied after `overlay set-type Disk` / swapfile for cross-host
  //      RAM->Disk replay safety)
  //   5. Volumes (non-bulk or bulk + explicit exceptions) and file/registry exclusions
  //   6. Final `filter enable` (enabling UWF while Current UWF is off enables
  //      Passthrough on Disk, so Disk Passthrough=off must follow)
  //   7. Post-`filter enable` Disk `overlay set-passthrough off`
  const auto targetOverlayType = targetOverlay.overlay.type;

  OverlayPolicyDelta preTypePolicy;
  OverlayPolicyDelta postStoragePolicy;
  std::optional<QString> swapfileVolume = plan.maintenance.storageVolume;
  if (!swapfileVolume && targetOverlayType == core::OverlayType::Disk) swapfileVolume = observedConfiguredSwapfileVolume(plan);

  for (const auto& phase : phases) {
    if (const auto* policy = std::get_if<ConfigurationOverlayPolicyPhase>(&phase)) {
      auto& bucket = policy->order == OverlayPolicyPhaseOrder::BeforeSettings ? preTypePolicy : postStoragePolicy;
      if (policy->changes.passthrough) bucket.passthrough = policy->changes.passthrough;
      if (policy->changes.persistent) bucket.persistent = policy->changes.persistent;
      if (policy->changes.readOnlyMedia) bucket.readOnlyMedia = policy->changes.readOnlyMedia;
      if (policy->changes.reset) bucket.reset = policy->changes.reset;
    }
  }
  // Emit the full normalized final target flags whenever overlay flags were
  // observed, including across RAM <-> Disk transitions so replaying on a host
  // already in the target type cannot retain stale Persistent/Passthrough bits.
  if (const auto& finalFlags = targetOverlay.flags) {
    if (!postStoragePolicy.passthrough && !preTypePolicy.passthrough) postStoragePolicy.passthrough = finalFlags->passthrough();
    if (!postStoragePolicy.persistent && !preTypePolicy.persistent) postStoragePolicy.persistent = finalFlags->persistent();
    if (!postStoragePolicy.readOnlyMedia && !preTypePolicy.readOnlyMedia) postStoragePolicy.readOnlyMedia = finalFlags->readOnlyMedia();
  }
  const bool deferDiskPassthroughOff = finalFilterEnable && targetOverlayType == core::OverlayType::Disk && postStoragePolicy.passthrough == false;
  if (deferDiskPassthroughOff) postStoragePolicy.passthrough.reset();
  const bool immediateDiskPassthroughOffAfterDisable = !finalFilterEnable && overlayBaseline.type == core::OverlayType::Disk &&
                                                       targetOverlayType == core::OverlayType::Disk && postStoragePolicy.passthrough == false;

  std::vector<UwfmgrCommand> commands;
  const auto append = [&](const std::vector<UwfmgrCommand>& extra) { commands.insert(commands.end(), extra.begin(), extra.end()); };

  // 0. Upfront filter disable (and immediate Disk Passthrough=off restoration).
  if (!finalFilterEnable) {
    commands.push_back(makeCommand(UwfmgrKind::FilterDisable));
    if (immediateDiskPassthroughOffAfterDisable) commands.push_back(makeCommand(UwfmgrKind::OverlaySetPassthrough, {"off"}));
  }

  // 1. Pre-type policy cleanup.
  append(renderPolicyChanges(preTypePolicy));

  // 2. Overlay size/type/thresholds (render the writable target directly).
  const auto overlayCommands = renderOverlayChanges(overlayBaseline, writableObservedOverlay(sessionOverlay));
  const bool emitsDiskType = std::ranges::any_of(overlayCommands, [](const auto& command) {
    return command.kind == UwfmgrKind::OverlaySetType && !command.args.empty() && command.args.front() == "Disk";
  });
  append(overlayCommands);

  // 3. Swapfile host creation (strictly before final overlay flags).
  if (swapfileVolume) {
    commands.push_back(makeCommand(UwfmgrKind::VolumeCreateSwapfile, {volumeCommandAddress(plan, swapfileVolume->toStdString())}));
  }

  // 4. Overlay flags (survive overlay type change and swapfile creation; avoid
  //    duplicating Passthrough=off when neither set-type Disk nor swapfile ran).
  if (immediateDiskPassthroughOffAfterDisable && !emitsDiskType && !swapfileVolume) postStoragePolicy.passthrough.reset();
  append(renderPolicyChanges(postStoragePolicy));

  // 5. Volumes (non-bulk or bulk + explicit exceptions) and file/registry exclusions.
  appendVolumeAndExclusionCommands(plan, volumeFilter, commands);

  // 6. Final filter enable.
  if (finalFilterEnable) commands.push_back(makeCommand(UwfmgrKind::FilterEnable));

  // 7. Post-filter-enable Disk Passthrough=off.
  if (deferDiskPassthroughOff) commands.push_back(makeCommand(UwfmgrKind::OverlaySetPassthrough, {"off"}));

  return {std::move(commands), omittedObservedOverlay};
}
std::vector<ConfigurationScriptOmission> changeOmissions(const ConfigurationPlan& plan) {
  using Kind = ConfigurationScriptOmissionKind;
  std::vector<ConfigurationScriptOmission> result;
  for (const auto& [drive, binding] : plan.changes.volumeBindings) {
    (void)binding;
    result.push_back({Kind::VolumeBinding, drive});
  }
  for (const auto* edits : {&plan.changes.addFileExclusions, &plan.changes.removeFileExclusions})
    for (const auto& [target, paths] : *edits)
      if (std::ranges::any_of(paths, [&](const auto& path) { return !fileCommandPath(plan, target, path); }))
        if (const ConfigurationScriptOmission omission{Kind::VolumeWithoutDrive, target}; std::ranges::find(result, omission) == result.end())
          result.push_back(omission);
  if (plan.changes.setPersistDomainSecretKey) result.push_back({Kind::DomainPersistence, {}});
  if (plan.changes.setPersistTSCAL) result.push_back({Kind::LicensePersistence, {}});
  if (plan.hasStagingChanges()) result.push_back({Kind::FileStaging, {}});
  if (!bulkScopeExportable(plan)) result.push_back({Kind::IncompleteVolumeScope, {}});
  return result;
}
ConfigurationScript expressibleScript(std::vector<UwfmgrCommand> commands, std::vector<ConfigurationScriptOmission> omissions) {
  const bool missingVolumeWithoutDrive =
      std::ranges::any_of(omissions, [](const auto& omission) { return omission.kind == ConfigurationScriptOmissionKind::VolumeWithoutDrive; });
  ConfigurationScript result{{}, std::move(omissions)};
  bool predecessorOmitted = false;
  for (auto& command : commands) {
    const bool unsupported = !isUwfmgrCommandRepresentable(command);
    const bool blockedFilterEnable = command.kind == UwfmgrKind::FilterEnable && missingVolumeWithoutDrive;
    if (unsupported || blockedFilterEnable || (command.requiresPrevious && predecessorOmitted)) {
      result.omissions.push_back({unsupported ? ConfigurationScriptOmissionKind::UnrepresentableArgument : ConfigurationScriptOmissionKind::DependentCommand,
                                  command.args.empty() ? std::string{} : command.args.front()});
      predecessorOmitted = true;
    } else {
      result.commands.push_back(std::move(command));
      predecessorOmitted = false;
    }
  }
  return result;
}
QString omissionDescription(const ConfigurationScriptOmissionKind kind) {
  switch (kind) {
    case ConfigurationScriptOmissionKind::VolumeBinding:
      return ApplicationText::tr("Volume binding");
    case ConfigurationScriptOmissionKind::DomainPersistence:
      return ApplicationText::tr("Domain Secret Key persistence");
    case ConfigurationScriptOmissionKind::LicensePersistence:
      return ApplicationText::tr("Terminal Services license persistence");
    case ConfigurationScriptOmissionKind::VolumeWithoutDrive:
      return ApplicationText::tr("Settings without a reliable drive-letter address");
    case ConfigurationScriptOmissionKind::FileStaging:
      return ApplicationText::tr("File staging");
    case ConfigurationScriptOmissionKind::UnrepresentableArgument:
      return ApplicationText::tr("Settings with control characters in paths or names");
    case ConfigurationScriptOmissionKind::DependentCommand:
      return ApplicationText::tr("Commands that depend on omitted settings");
    case ConfigurationScriptOmissionKind::InvalidObservedOverlayStorage:
      return ApplicationText::tr("Observed overlay storage outside the writable size/type range");
    case ConfigurationScriptOmissionKind::IncompleteVolumeScope:
      return ApplicationText::tr("Bulk unprotection requires a confirmed complete next-session volume scope.");
    case ConfigurationScriptOmissionKind::IncompleteVolumeInventory:
      return ApplicationText::tr("The next-session volume inventory is incomplete; offline or unenumerated volumes may be missing.");
    case ConfigurationScriptOmissionKind::CurrentSessionAction:
      return ApplicationText::tr("Current-session actions (HORM, FullCommit, and persistent overlay reset; export them from Pending changes)");
    case ConfigurationScriptOmissionKind::OverlayStorageLocation:
      return ApplicationText::tr("Disk overlay storage location");
  }
  return {};
}
ConfigurationScript buildChangeScript(const ConfigurationPlan& plan, const std::vector<ConfigurationPhase>& phases) {
  auto result = expressibleScript(renderConfigurationPlan(plan, phases), changeOmissions(plan));
  result.exportSupported = bulkScopeExportable(plan);
  return result;
}

ConfigurationScript buildTargetScript(const ConfigurationPlan& plan, const std::vector<ConfigurationPhase>& phases) {
  auto omissions = changeOmissions(plan);
  const auto append = [&](ConfigurationScriptOmission omission) {
    if (std::ranges::find(omissions, omission) == omissions.end()) omissions.push_back(std::move(omission));
  };
  using Kind = ConfigurationScriptOmissionKind;
  if (!plan.snapshot.next.volumeInventoryComplete) {
    append({Kind::IncompleteVolumeInventory, {}});
    return {{}, std::move(omissions), false, ConfigurationScriptScope::NextConfiguration};
  }
  auto rendered = renderPlannedConfiguration(plan, phases);
  if (rendered.omittedObservedOverlay) append({Kind::InvalidObservedOverlayStorage, {}});
  const auto target = configurationOverlayTarget(plan);
  const auto targetOverlayType = target.overlay.type;
  // uwfmgr can create a swapfile on an explicit volume, but has no command to
  // clear an existing explicit SwapfileSize marker back to SystemDriveDefault.
  // Report OverlayStorageLocation whenever a Disk target emits no swapfile command.
  if (targetOverlayType == core::OverlayType::Disk && !plan.maintenance.storageVolume && !observedConfiguredSwapfileVolume(plan))
    append({Kind::OverlayStorageLocation, {}});
  for (const auto& volume : plan.snapshot.next.volumes) {
    const auto address = recordDriveLetter(plan, volume);
    const auto& identity = address.empty() ? volume.volumeName : address;
    append({Kind::VolumeBinding, identity});
    if (address.empty() && !compat::parseVolumeId(volume.volumeName) && plan.maintenance.allVolumesProtected != false)
      append({Kind::VolumeWithoutDrive, volume.volumeName});
  }
  for (const auto& [volume, paths] : plan.snapshot.next.fileExclusions)
    if (std::ranges::any_of(paths, [&](const auto& path) { return !fileCommandPath(plan, volume, path, true); })) append({Kind::VolumeWithoutDrive, volume});
  append({Kind::DomainPersistence, {}});
  append({Kind::LicensePersistence, {}});
  auto commands = std::move(rendered.commands);
  // A reproducible next-session snapshot is applied with UWF disabled. Actions
  // admitted against the active session belong only to the Pending changes
  // product. Project the command scope before building the dependency chain,
  // including a leading reset cancellation that preceded configuration writes.
  const auto erased = std::erase_if(commands, [](const auto& command) { return isCurrentSessionAction(command.kind); });
  if (erased != 0 || plan.maintenance.hormEnabled || plan.maintenance.fullCommit || plan.overlayPolicy.reset) append({Kind::CurrentSessionAction, {}});
  chainConfigurationDependencies(plan, commands);
  auto result = expressibleScript(std::move(commands), std::move(omissions));
  result.scope = ConfigurationScriptScope::NextConfiguration;
  result.exportSupported = bulkScopeExportable(plan);
  return result;
}
}  // namespace

ConfigurationScript configurationChangeScript(const ConfigurationPlan& plan) { return buildChangeScript(plan, configurationPhases(plan)); }

ConfigurationScript configurationTargetScript(const ConfigurationPlan& plan) { return buildTargetScript(plan, configurationPhases(plan)); }

ConfigurationScripts configurationScripts(const ConfigurationPlan& plan) {
  const auto phases = configurationPhases(plan);
  return {buildChangeScript(plan, phases), buildTargetScript(plan, phases)};
}

std::string configurationScriptScope(const ConfigurationScript& script) {
  std::string text;
  if (script.scope == ConfigurationScriptScope::NextConfiguration && !script.commands.empty()) {
    const bool removesExclusions = std::ranges::any_of(script.commands, [](const auto& command) {
      return command.kind == UwfmgrKind::FileRemoveExclusion || command.kind == UwfmgrKind::RegistryRemoveExclusion;
    });
    text =
        (removesExclusions
             ? ApplicationText::tr(
                   "This configuration snapshot includes settings that require UWF disabled in the current session. Disable UWF and restart before running it. "
                   "This script includes explicit exclusion removals from pending changes; other existing file and registry exclusions are kept.")
             : ApplicationText::tr(
                   "This configuration snapshot includes settings that require UWF disabled in the current session. Disable UWF and restart before running it. "
                   "File and registry exclusions in this script are additive and do not remove existing exclusions."))
            .toStdString();
  }
  if (script.omissions.empty()) return text;
  if (!text.empty()) text += "\n\n";
  text += ApplicationText::tr("This script contains only settings supported by uwfmgr commands. Not included:").toStdString();
  std::set<ConfigurationScriptOmissionKind> described;
  for (const auto& omission : script.omissions) {
    if (!described.insert(omission.kind).second) continue;
    // Scope comments describe controlled setting categories, never arbitrary
    // target names or paths that could become CMD syntax when copied.
    text += "\n- " + omissionDescription(omission.kind).toStdString();
  }
  return text;
}

std::string configurationScriptExportRestriction(const ConfigurationScript& script) {
  if (script.exportSupported) return {};
  std::string text;
  std::set<ConfigurationScriptOmissionKind> described;
  for (const auto& omission : script.omissions) {
    if (omission.kind != ConfigurationScriptOmissionKind::IncompleteVolumeScope && omission.kind != ConfigurationScriptOmissionKind::IncompleteVolumeInventory)
      continue;
    if (!described.insert(omission.kind).second) continue;
    if (!text.empty()) text += '\n';
    text += omissionDescription(omission.kind).toStdString();
  }
  return text;
}

std::string renderConfigurationScript(const ConfigurationScript& script) {
  return renderUwfmgrCommandScript(script.commands, configurationScriptScope(script));
}
}  // namespace uwf::app
