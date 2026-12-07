// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/contracts/ConfigurationPlan.h"

#include <QSet>
#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

#include "application/configuration/contracts/ConfiguredExclusionIdentity.h"
#include "application/localization/ApplicationText.h"
#include "application/paths/ExclusionCoverage.h"
#include "application/paths/PathPolicy.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "application/staging/editing/FileStagingConflictPolicy.h"
#include "domain/uwf/contracts/Types.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/paths/DriveLetter.h"
#include "foundation/paths/RegistryPath.h"
#include "foundation/text/StringUtil.h"

namespace uwf::app {
namespace {
QStringList fileExclusionPaths(const core::SessionSnapshot& session) {
  QStringList result;
  for (const auto& [identity, patterns] : session.fileExclusions) {
    const auto id = compat::parseVolumeId(identity);
    const auto volume = std::ranges::find_if(session.volumes, [&](const auto& item) {
      return equalAsciiInsensitive(item.volumeName, identity) || (id && compat::parseVolumeId(item.volumeName) == id);
    });
    // Provider strings are literal patterns owned by this configuration, even
    // when a pattern itself resembles a GUID address. Add exactly one explicit
    // shell; a GUID-only volume remains addressable without borrowing a letter.
    const auto owner = id ? id : volume == session.volumes.end() ? std::nullopt : compat::parseVolumeId(volume->volumeName);
    if (owner) {
      for (const auto& pattern : patterns) result.append(paths::volumeFilePath({*owner, QString::fromStdString(pattern)}));
      continue;
    }
    const auto letter = volume == session.volumes.end() ? drive::normalize(identity) : core::volumeMountDriveLetter(*volume);
    if (letter.empty()) continue;
    for (const auto& pattern : patterns) result.append(QString::fromStdString(letter + pattern));
  }
  return result;
}
FileStagingVolumeIdentities fileVolumeIdentities(const core::SessionSnapshot& session, FileStagingVolumeIdentities mounted) {
  FileStagingVolumeIdentities physical;
  for (const auto& volume : session.volumes) {
    const auto id = compat::parseVolumeId(volume.volumeName);
    const auto address = core::volumeMountDriveLetter(volume);
    if (!id || address.empty()) continue;
    const auto [position, inserted] = physical.emplace(QString::fromStdString(address), *id);
    if (!inserted && position->second != *id) throw std::runtime_error("Multiple UWF configurations apply to the selected volume");
  }
  for (const auto& [address, identity] : physical) mounted.insert_or_assign(address, identity);
  return mounted;
}
QString fileTargetPath(const core::SessionSnapshot& session, const std::string& target, const std::string& path,
                       const FileStagingVolumeIdentities& identities) {
  const auto* volume = core::findVolumeConfiguration(session, target);
  const auto owner = compat::parseVolumeId(volume ? volume->volumeName : target);
  const auto address = QString::fromStdString(path);
  if (const auto resolved = paths::resolveVolumeFilePath(address, identities, owner.value_or(std::string{}))) {
    if (owner && resolved->volume != *owner) throw std::invalid_argument("The file exclusion address belongs to a different volume");
    return paths::volumeFilePath(*resolved);
  }
  const auto letter = volume ? core::volumeMountDriveLetter(*volume) : drive::normalize(target);
  return qualifyFileExclusionPath(address, QString::fromStdString(letter));
}
}  // namespace

void validateFileStagingTarget(const ConfigurationPlan& plan) {
  if (!plan.staging || plan.staging->after.isEmpty()) return;
  // Validate the relation whenever either side is edited. Unrelated operations
  // such as disabling HORM must remain available for an existing bad baseline.
  if (!plan.hasStagingChanges() && plan.changes.addFileExclusions.empty() && plan.changes.removeFileExclusions.empty()) return;
  auto next = fileExclusionPaths(plan.snapshot.next);
  std::optional<FileStagingVolumeIdentities> nextIdentities;
  const auto resolveNextIdentities = [&]() -> const FileStagingVolumeIdentities& {
    if (!nextIdentities) nextIdentities = fileVolumeIdentities(plan.snapshot.next, plan.staging->volumeIdentities);
    return *nextIdentities;
  };
  if (!plan.changes.removeFileExclusions.empty()) {
    const auto& identities = resolveNextIdentities();
    QSet<QString> removedKeys;
    for (const auto& [drive, patterns] : plan.changes.removeFileExclusions)
      for (const auto& pattern : patterns) removedKeys.insert(configuredExclusionKey(fileTargetPath(plan.snapshot.next, drive, pattern, identities)));
    next.removeIf([&](const auto& item) { return removedKeys.contains(configuredExclusionKey(item)); });
  }
  if (!plan.changes.addFileExclusions.empty()) {
    const auto& identities = resolveNextIdentities();
    for (const auto& [drive, patterns] : plan.changes.addFileExclusions)
      for (const auto& pattern : patterns) next.append(fileTargetPath(plan.snapshot.next, drive, pattern, identities));
  }
  // Current exclusions govern commits before restart even when reviewed changes remove their Next entries.
  const auto rejectConflict = [&](const QStringList& patterns, const FileStagingVolumeIdentities& identities) {
    if (const auto conflict = firstFileStagingExclusionConflict(plan.staging->after, patterns, identities)) {
      const auto exclusion = QString::fromStdString(plan.displayFileExclusionPath({}, conflict->exclusion.toStdString()));
      throw std::invalid_argument(
          ApplicationText::tr("File staging conflicts with a file exclusion:\n%1\n%2").arg(conflict->entry.path, exclusion).toStdString());
    }
  };
  rejectConflict(fileExclusionPaths(plan.snapshot.current), fileVolumeIdentities(plan.snapshot.current, plan.staging->volumeIdentities));
  rejectConflict(next, resolveNextIdentities());
}

std::string fileExclusionTargetRequirement() {
  return ApplicationText::tr("Enable volume protection in this draft before adding file exclusions.").toStdString();
}

bool nextVolumeRegistrationExists(const core::SessionSnapshot& next, const std::string_view target) {
  return core::findVolumeConfiguration(next, target) != nullptr;
}
VolumeBulkProtection volumeBulkProtection(const OverlayMaintenanceDetails& snapshot, const std::optional<bool> requested, const std::string_view volume) {
  if (!requested) return {};
  const auto& members = *requested ? snapshot.bulkProtection.protectAll.targetVolumes : snapshot.bulkProtection.unprotectAll.targetVolumes;
  if (!members) return {requested, {}};
  const auto id = compat::parseVolumeId(volume);
  if (id && std::ranges::any_of(*members, [&](const auto& member) { return compat::parseVolumeId(member.toStdString()) == id; })) return {requested, *id};
  return {};
}
void validateFileExclusionTargets(const core::PendingChanges& changes, const core::SessionSnapshot& next, const bool bulkProtectionPrecedes,
                                  const std::optional<OverlayMaintenanceDetails>& maintenanceSnapshot) {
  const auto validTarget = [](const auto& target) { return !drive::normalize(target).empty() || compat::parseVolumeId(target).has_value(); };
  const auto identity = [&](const std::string& target) {
    if (const auto* volume = core::findVolumeConfiguration(next, target)) return compat::normalizeVolumeId(volume->volumeName);
    if (const auto parsed = compat::parseVolumeId(target)) return *parsed;
    const auto letter = drive::normalize(target);
    if (!letter.empty() && maintenanceSnapshot && maintenanceSnapshot->storage.volumes) {
      for (const auto& observed : *maintenanceSnapshot->storage.volumes) {
        if (drive::normalize(observed.driveLetter.toStdString()) == letter) {
          if (const auto id = compat::parseVolumeId(observed.id.toStdString())) return *id;
        }
      }
    }
    return letter;
  };
  for (const auto& [target, value] : changes.volumeProtect) {
    (void)value;
    if (!validTarget(target)) throw std::invalid_argument("Volume protection requires a drive letter or a complete volume GUID");
  }
  for (const auto& [target, value] : changes.volumeBindings) {
    (void)value;
    if (!validTarget(target)) throw std::invalid_argument("Volume binding requires a drive letter or a complete volume GUID");
  }
  for (const auto& [target, paths] : changes.removeFileExclusions)
    if (!paths.empty() && !validTarget(target)) throw std::invalid_argument("File exclusion changes require a drive letter or a complete volume GUID");
  for (const auto& [target, paths] : changes.addFileExclusions) {
    if (paths.empty()) continue;
    if (!validTarget(target)) throw std::invalid_argument("File exclusion changes require a drive letter or a complete volume GUID");
    const bool registered = nextVolumeRegistrationExists(next, target);
    const auto selected = identity(target);
    const bool protecting = std::ranges::any_of(changes.volumeProtect, [&](const auto& entry) { return entry.second && identity(entry.first) == selected; });
    const bool bulkRegisters = bulkProtectionPrecedes && maintenanceSnapshot && volumeBulkProtection(*maintenanceSnapshot, true, selected).confirmed() == true;
    if (!hasPlannedVolumeConfiguration(registered, protecting || bulkRegisters)) throw std::invalid_argument(fileExclusionTargetRequirement());
  }
}

namespace {
std::vector<ConfigurationOperation> settingsOperations(const core::PendingChanges& changes, const bool writeStaging) {
  using Kind = ConfigurationOperationKind;
  std::vector<ConfigurationOperation> result;
  const auto add = [&](Kind kind, std::string target = {}) { result.push_back({kind, std::move(target)}); };
  if (writeStaging) add(Kind::Staging);
  if (changes.setFilterEnabled) add(Kind::Filter);
  if (changes.setOverlay.type) add(Kind::OverlayType);
  if (changes.setOverlay.maximumSizeMb) add(Kind::OverlaySize);
  if (changes.setOverlay.warningThresholdMb) add(Kind::WarningThreshold);
  if (changes.setOverlay.criticalThresholdMb) add(Kind::CriticalThreshold);
  for (const auto& [drive, value] : changes.volumeProtect) {
    (void)value;
    add(Kind::VolumeProtection, drive);
  }
  for (const auto& [drive, value] : changes.volumeBindings) {
    (void)value;
    add(Kind::VolumeBinding, drive);
  }
  for (const auto& [drive, paths] : changes.addFileExclusions)
    for (const auto& path : paths) add(Kind::AddFileExclusion, drive + path);
  for (const auto& [drive, paths] : changes.removeFileExclusions)
    for (const auto& path : paths) add(Kind::RemoveFileExclusion, drive + path);
  for (const auto& path : changes.addRegistryExclusions) add(Kind::AddRegistryExclusion, path);
  for (const auto& path : changes.removeRegistryExclusions) add(Kind::RemoveRegistryExclusion, path);
  if (changes.setPersistDomainSecretKey) add(Kind::DomainPersistence);
  if (changes.setPersistTSCAL) add(Kind::LicensePersistence);
  return result;
}
}  // namespace

std::vector<ConfigurationOperation> ConfigurationSettingsPhase::operations() const { return settingsOperations(settings, staging && staging->count() != 0); }
std::vector<ConfigurationOperation> maintenanceOperations(const OverlayMaintenanceChanges& changes) {
  using Kind = ConfigurationOperationKind;
  std::vector<ConfigurationOperation> result;
  const auto add = [&](Kind kind, std::string target = {}) { result.push_back({kind, std::move(target)}); };
  if (changes.allVolumesProtected) add(*changes.allVolumesProtected ? Kind::ProtectAllVolumes : Kind::UnprotectAllVolumes);
  if (changes.storageVolume) add(Kind::OverlayStorage, changes.storageVolume->toStdString());
  if (changes.hormEnabled) add(Kind::Horm);
  if (changes.fullCommit) add(Kind::FullCommit);
  return result;
}
std::vector<ConfigurationOperation> ConfigurationPlan::operations() const {
  using Kind = ConfigurationOperationKind;
  auto result = settingsOperations(changes, hasStagingChanges());
  const auto add = [&](Kind kind) { result.push_back({kind, {}}); };
  if (overlayPolicy.passthrough) add(Kind::OverlayPassthrough);
  if (overlayPolicy.persistent) add(Kind::OverlayPersistent);
  if (overlayPolicy.readOnlyMedia) add(Kind::OverlayReadOnlyMedia);
  if (overlayPolicy.reset) add(Kind::ResetPersistentState);
  auto actions = maintenanceOperations(maintenance);
  result.insert(result.end(), std::make_move_iterator(actions.begin()), std::make_move_iterator(actions.end()));
  return result;
}
std::string ConfigurationPlan::volumeDriveLetter(const std::string_view target) const {
  if (target.empty()) return {};
  const auto* next = core::findVolumeConfiguration(snapshot.next, target);
  const auto* current = core::findVolumeConfiguration(snapshot.current, target);
  const auto id = compat::parseVolumeId(next ? next->volumeName : current ? current->volumeName : std::string(target));
  if (!id) return drive::normalize(std::string(target));

  // If any session or maintenance inventory positively observed this volume as
  // unmounted/letterless, never substitute a stale letter from another snapshot.
  const auto observedNext = next && next->physicalDriveLetter.has_value() ? std::optional{core::volumeMountDriveLetter(*next)} : std::nullopt;
  const auto observedCurrent = current && current->physicalDriveLetter.has_value() ? std::optional{core::volumeMountDriveLetter(*current)} : std::nullopt;
  std::optional<std::string> observedMaintenance;
  if (maintenanceSnapshot && maintenanceSnapshot->storage.volumes) {
    for (const auto& physical : *maintenanceSnapshot->storage.volumes) {
      if (compat::parseVolumeId(physical.id.toStdString()) != id) continue;
      observedMaintenance = drive::normalize(physical.driveLetter.toStdString());
      break;
    }
  }
  if ((observedNext && observedNext->empty()) || (observedCurrent && observedCurrent->empty()) || (observedMaintenance && observedMaintenance->empty())) {
    return {};
  }
  if (observedNext && observedCurrent && *observedNext != *observedCurrent) return {};
  const auto sessionLetter = observedNext ? *observedNext : observedCurrent.value_or(std::string{});
  if (!sessionLetter.empty() && observedMaintenance && !observedMaintenance->empty() && sessionLetter != *observedMaintenance) return {};

  std::string candidate;
  // Prefer the fresher maintenance snapshot over physicalVolumes, which
  // MainWindowViewModel rebase keeps from an earlier full refresh.
  if (observedMaintenance && !observedMaintenance->empty()) {
    candidate = *observedMaintenance;
  } else if (!sessionLetter.empty()) {
    candidate = sessionLetter;
  } else {
    for (const auto& physical : physicalVolumes) {
      if (compat::parseVolumeId(physical.volumeName) != id) continue;
      if (const auto letter = drive::normalize(physical.driveLetter); !letter.empty()) {
        candidate = letter;
        break;
      }
    }
    if (candidate.empty() && staging) {
      for (const auto& [mountedLetter, volumeId] : staging->volumeIdentities) {
        if (compat::parseVolumeId(volumeId) != id) continue;
        if (const auto letter = drive::normalize(mountedLetter.toStdString()); !letter.empty()) {
          candidate = letter;
          break;
        }
      }
    }
  }
  if (candidate.empty()) return {};

  // Fall back to GUID whenever any observed source assigns this drive letter to another volume.
  for (const auto* session : {&snapshot.next, &snapshot.current}) {
    for (const auto& record : session->volumes) {
      if (core::volumeMountDriveLetter(record) == candidate && compat::parseVolumeId(record.volumeName) != id) return {};
    }
  }
  if (maintenanceSnapshot && maintenanceSnapshot->storage.volumes) {
    for (const auto& physical : *maintenanceSnapshot->storage.volumes) {
      if (drive::normalize(physical.driveLetter.toStdString()) == candidate && compat::parseVolumeId(physical.id.toStdString()) != id) return {};
    }
  }
  for (const auto& physical : physicalVolumes) {
    if (drive::normalize(physical.driveLetter) == candidate && compat::parseVolumeId(physical.volumeName) != id) return {};
  }
  if (staging) {
    for (const auto& [mountedLetter, volumeId] : staging->volumeIdentities) {
      if (drive::normalize(mountedLetter.toStdString()) == candidate && compat::parseVolumeId(volumeId) != id) return {};
    }
  }
  return candidate;
}
std::string ConfigurationPlan::displayFileExclusionPath(const std::string_view target, const std::string_view path) const {
  const auto text = QString::fromUtf8(path.data(), static_cast<qsizetype>(path.size()));
  if (const auto address = paths::splitVolumeFilePath(text)) {
    if (compat::parseVolumeId(address->volume)) {
      if (const auto letter = volumeDriveLetter(address->volume); !letter.empty()) return letter + address->relativePath.toStdString();
    }
    return std::string(path);
  }
  if (text.startsWith(u'\\') && !text.startsWith(QStringLiteral("\\\\"))) {
    if (const auto letter = volumeDriveLetter(target); !letter.empty()) return letter + std::string(path);
  }
  return std::string(path);
}
ConfigurationActivationTiming ConfigurationPlan::activationTiming(const ConfigurationOperationKind operation) const {
  using Timing = ConfigurationActivationTiming;
  switch (operation) {
    case ConfigurationOperationKind::Staging:
    case ConfigurationOperationKind::Horm:
    case ConfigurationOperationKind::FullCommit:
      return Timing::OnApply;
    case ConfigurationOperationKind::Filter:
      if (snapshot.uwfAvailable && changes.setFilterEnabled) {
        if (*changes.setFilterEnabled == snapshot.current.filter.enabled) return Timing::OnApply;
        if (!*changes.setFilterEnabled && snapshot.current.filter.enabled &&
            core::effectiveReadOnlyMedia(policySnapshot.configurationModeState(snapshot).runtime) == true)
          return Timing::Mixed;
      }
      return Timing::AfterRestart;
    case ConfigurationOperationKind::WarningThreshold:
    case ConfigurationOperationKind::CriticalThreshold:
      // Both setters persist Dynamic values and update the live driver when
      // UWF is running. Otherwise the next UWF startup consumes those values.
      return snapshot.current.filter.enabled ? Timing::OnApply : Timing::WhenUwfStarts;
    default:
      return Timing::AfterRestart;
  }
}

ConfigurationActivationTiming ConfigurationPlan::activationTiming() const {
  using Timing = ConfigurationActivationTiming;
  std::optional<Timing> result;
  for (const auto& operation : operations()) {
    const auto timing = activationTiming(operation.kind);
    if (result && *result != timing) return Timing::Mixed;
    result = timing;
  }
  return result.value_or(Timing::OnApply);
}

bool ConfigurationPlan::requiresPolicyContext() const {
  return maintenance.storageVolume.has_value() || !overlayPolicy.empty() || preservesDiskPassthroughOffOnFilterChange(*this, policySnapshot) ||
         (policySnapshot.transportAvailable && changes.setOverlay.touchesTypeOrSize());
}

namespace {
struct StagingPlanSynthesis {
  std::vector<ConfigurationOperation> completionAlternatives{};
  std::vector<std::string> autoAddedRegistryExclusions{};
  std::vector<std::string> autoRemovedRegistryExclusions{};
};

StagingPlanSynthesis synthesizeStagingRegistryExclusions(core::PendingChanges& pending, const core::UwfSnapshot& snapshot,
                                                         std::optional<FileStagingChanges>& staging, const OverlayPolicySnapshot* policy) {
  StagingPlanSynthesis synthesis;
  const bool stagingWasEdited = staging && staging->count() > 0;
  const std::string root(kFileStagingRegistryRoot);
  const auto isOwnedRoot = [](const auto& key) { return isOwnedFileStagingRegistryRoot(QString::fromStdString(key)); };
  const auto isCanonicalRoot = [](const auto& key) { return isFileStagingRegistryRoot(QString::fromStdString(key)); };
  const auto retainedExclusions = [&] {
    auto retained = snapshot.next.registryExclusions;
    std::erase_if(retained, [&](const auto& key) {
      return std::ranges::any_of(pending.removeRegistryExclusions, [&](const auto& removed) { return equalAsciiInsensitive(key, removed); });
    });
    return retained;
  };
  const auto coversRoot = [&](const auto& keys) { return registryExclusionCoverage(keys, QString::fromStdString(root)).writesBypass(); };
  // On hosts without OverlayFlags (e.g. WMI-only), exclusions cannot certify direct
  // writes, so never auto-exclude kFileStagingRegistryRoot or block its removal.
  const bool exclusionsTrustworthy = policy ? policy->supportsNextExclusionDurability(snapshot) : !snapshot.runtime.currentOverlayFlags.isUnsupported();
  const auto mode = policy ? policy->configurationModeState(snapshot) : core::configurationModeState(snapshot);
  const bool canAutoRemoveExclusion = core::configurationWriteRestriction(mode) == core::ConfigurationWriteRestriction::None;
  auto target = retainedExclusions();
  target.insert(target.end(), pending.addRegistryExclusions.begin(), pending.addRegistryExclusions.end());
  // Only canonical root spellings or actual write-bypassing ancestors protect
  // FileStaging across restarts. Trailing-separator variants never bypass writes
  // and cause UnreliableCommit conflicts, so removing them must not require a
  // staging rewrite (which would deadlock against the same Current conflict).
  const bool removalNeedsEmptyConfirmation = exclusionsTrustworthy && (std::ranges::any_of(pending.removeRegistryExclusions, isCanonicalRoot) ||
                                                                       (coversRoot(snapshot.next.registryExclusions) && !coversRoot(target)));
  if (!staging && removalNeedsEmptyConfirmation) staging = FileStagingChanges{{}, {}, true};
  // Existing state participates in admission without creating writes. Repair
  // durability only for a staging write or an edited coverage dependency.
  if (staging && (stagingWasEdited || removalNeedsEmptyConfirmation)) {
    // Only the canonical root protects descendants in the driver; removing a
    // malformed trailing-separator spelling stays in removeRegistryExclusions so
    // the plan cleans it up while adding canonical replacement coverage below.
    if (exclusionsTrustworthy && !staging->after.isEmpty()) std::erase_if(pending.removeRegistryExclusions, isCanonicalRoot);
    auto retained = retainedExclusions();
    target = retained;
    target.insert(target.end(), pending.addRegistryExclusions.begin(), pending.addRegistryExclusions.end());
    if (staging->after.isEmpty()) {
      if (removalNeedsEmptyConfirmation) staging->persistencePending = true;
      if (stagingWasEdited && canAutoRemoveExclusion && std::ranges::none_of(pending.addRegistryExclusions, isOwnedRoot))
        for (const auto& key : snapshot.next.registryExclusions)
          if (isOwnedRoot(key) &&
              std::ranges::none_of(pending.removeRegistryExclusions, [&](const auto& removed) { return equalAsciiInsensitive(key, removed); })) {
            pending.removeRegistryExclusions.push_back(key);
            synthesis.autoRemovedRegistryExclusions.push_back(key);
          }
      if (std::ranges::any_of(snapshot.next.registryExclusions, isOwnedRoot))
        for (const auto& key : pending.removeRegistryExclusions)
          if (isOwnedRoot(key)) synthesis.completionAlternatives.push_back({ConfigurationOperationKind::RemoveRegistryExclusion, key});
    } else if (exclusionsTrustworthy && !registryExclusionCoverage(target, QString::fromStdString(root)).writesBypass()) {
      pending.addRegistryExclusions.push_back(root);
      synthesis.autoAddedRegistryExclusions.push_back(root);
    }
    if (exclusionsTrustworthy && !staging->after.isEmpty() && !registryExclusionCoverage(retained, QString::fromStdString(root)).writesBypass())
      for (const auto& key : pending.addRegistryExclusions)
        if (registryExclusionCoverage(std::vector<std::string>{key}, QString::fromStdString(root)).writesBypass())
          synthesis.completionAlternatives.push_back({ConfigurationOperationKind::AddRegistryExclusion, key});
    if (!synthesis.completionAlternatives.empty()) staging->persistencePending = true;
  }
  return synthesis;
}
}  // namespace

std::size_t pendingConfigurationCount(const ConfigurationChanges& changes, const core::UwfSnapshot& snapshot, std::optional<FileStagingChanges> staging,
                                      const OverlayPolicySnapshot* policy) {
  auto pending = changes.settings;
  (void)synthesizeStagingRegistryExclusions(pending, snapshot, staging, policy);
  return ConfigurationChanges{pending, changes.overlayPolicy, changes.maintenance}.count() + (staging ? staging->count() : 0);
}

ConfigurationPlan planConfiguration(core::PendingChanges pending, core::UwfSnapshot snapshot, std::optional<FileStagingChanges> staging,
                                    const OverlayPolicySnapshot* policy) {
  auto synthesis = synthesizeStagingRegistryExclusions(pending, snapshot, staging, policy);
  ConfigurationPlan plan{std::move(pending), std::move(snapshot), std::move(staging), std::move(synthesis.completionAlternatives)};
  plan.autoAddedRegistryExclusions = std::move(synthesis.autoAddedRegistryExclusions);
  plan.autoRemovedRegistryExclusions = std::move(synthesis.autoRemovedRegistryExclusions);
  return plan;
}

ConfigurationChanges ConfigurationPlan::userConfigurationChanges() const {
  auto settings = changes;
  const auto strip = [](std::vector<std::string>& target, const std::vector<std::string>& synthesized) {
    if (synthesized.empty()) return;
    std::erase_if(target, [&](const std::string& key) {
      return std::ranges::any_of(synthesized, [&](const std::string& autoKey) { return equalAsciiInsensitive(key, autoKey); });
    });
  };
  strip(settings.addRegistryExclusions, autoAddedRegistryExclusions);
  strip(settings.removeRegistryExclusions, autoRemovedRegistryExclusions);
  return {std::move(settings), overlayPolicy, maintenance};
}

void ConfigurationPlan::setOverlayObservations(OverlayPolicySnapshot policy, std::optional<OverlayMaintenanceSnapshot> observed) {
  if (observed) policy.fillUnobserved(observed->policy);
  policySnapshot = std::move(policy);
  maintenanceSnapshot = std::move(observed);
}
ConfigurationPlan reviewApplicationConfiguration(ConfigurationReviewInput input) {
  if (input.maintenanceSnapshot) input.policy.fillUnobserved(input.maintenanceSnapshot->policy);
  auto plan = planConfiguration(std::move(input.changes.settings), std::move(input.snapshot), std::move(input.staging), &input.policy);
  plan.overlayPolicy = std::move(input.changes.overlayPolicy);
  plan.setOverlayObservations(std::move(input.policy), std::move(input.maintenanceSnapshot));
  plan.physicalVolumes = std::move(input.physicalVolumes);
  plan.maintenance = std::move(input.changes.maintenance);
  return plan;
}
ConfigurationPlan planApplicationConfiguration(ConfigurationReviewInput input) {
  auto plan = reviewApplicationConfiguration(std::move(input));
  (void)configurationPhases(plan);
  return plan;
}
}  // namespace uwf::app
