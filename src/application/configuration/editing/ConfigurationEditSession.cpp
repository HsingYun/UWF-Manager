// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/editing/ConfigurationEditSession.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <utility>

#include "application/configuration/contracts/ConfigurationActions.h"
#include "application/configuration/editing/ConfigurationEditSessionState.h"
#include "application/configuration/editing/GlobalConfigurationEditor.h"
#include "application/configuration/volumes/VolumeConfigurationEditor.h"
#include "application/identity/contracts/ObjectIdentity.h"
#include "domain/uwf/contracts/Types.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/paths/DriveLetter.h"

namespace uwf::app {
namespace {
std::vector<std::string> sortedPaths(const QSet<QString>& paths) {
  auto sorted = paths.values();
  std::ranges::sort(sorted, [](const QString& first, const QString& second) { return compareObjectNames(first, second) < 0; });
  sorted.removeDuplicates();
  std::vector<std::string> result;
  result.reserve(static_cast<std::size_t>(sorted.size()));
  for (const auto& path : std::as_const(sorted)) result.push_back(path.toStdString());
  return result;
}
std::vector<std::string> fileOperationPaths(const ExclusionDraft& draft, const QSet<QString>& selections, const std::string& volumeAddress) {
  std::vector<std::string> result;
  result.reserve(static_cast<std::size_t>(selections.size()));
  for (const auto& path : selections) {
    if (volumeAddress.empty()) {
      const auto address = draft.fileAddress(path);
      if (address && !address->volume.empty()) result.push_back(paths::volumeFilePath(*address).toStdString());
    } else {
      result.push_back(volumeAddress + draft.filePattern(path).toStdString());
    }
  }
  return result;
}
using Editors = std::vector<std::shared_ptr<VolumeConfigurationEditor>>;

ConfigurationChanges unfinishedChanges(ConfigurationChanges requested, const ConfigurationApplyResult& result) {
  using Kind = ConfigurationOperationKind;
  std::set<std::pair<Kind, std::string>> completed;
  bool anyOverlayVerificationFailed = false;
  std::set<OverlayProperty> failedVerificationNodes;
  for (const auto& step : result.steps) {
    if (step.operation && step.outcome == ConfigurationStepOutcome::Succeeded) completed.emplace(step.operation->kind, step.operation->target);
    if (step.outcome == ConfigurationStepOutcome::VerificationFailed) {
      if (const auto* policyFailure = step.policyFailure())
        failedVerificationNodes.insert(policyFailure->node);
      else
        anyOverlayVerificationFailed = true;
    }
  }
  const auto nodeVerificationFailed = [&](const OverlayProperty node) { return anyOverlayVerificationFailed || failedVerificationNodes.contains(node); };
  const auto succeeded = [&](const Kind kind, const std::string& target = {}) { return completed.contains({kind, target}); };
  const auto scalar = [&](auto& field, const Kind kind) {
    if (succeeded(kind)) field.reset();
  };
  auto& settings = requested.settings;
  scalar(settings.setFilterEnabled, Kind::Filter);
  if (!nodeVerificationFailed(OverlayProperty::NextOverlayType)) scalar(settings.setOverlay.type, Kind::OverlayType);
  scalar(settings.setOverlay.maximumSizeMb, Kind::OverlaySize);
  scalar(settings.setOverlay.warningThresholdMb, Kind::WarningThreshold);
  scalar(settings.setOverlay.criticalThresholdMb, Kind::CriticalThreshold);
  scalar(settings.setPersistDomainSecretKey, Kind::DomainPersistence);
  scalar(settings.setPersistTSCAL, Kind::LicensePersistence);
  if (!nodeVerificationFailed(OverlayProperty::NextOverlayFlags)) {
    scalar(requested.overlayPolicy.passthrough, Kind::OverlayPassthrough);
    scalar(requested.overlayPolicy.persistent, Kind::OverlayPersistent);
    scalar(requested.overlayPolicy.readOnlyMedia, Kind::OverlayReadOnlyMedia);
  }
  // If FilterEnable/FilterDisable succeeded on Disk and its synthesized
  // Passthrough=off preservation step did not succeed, preserve Passthrough=off
  // across reconciliation so the forced Passthrough=on side effect is repaired on retry.
  if (succeeded(Kind::Filter) && !requested.overlayPolicy.passthrough.has_value()) {
    const bool passthroughPreservationFailed = std::ranges::any_of(result.steps, [](const auto& step) {
      return step.operation && step.operation->kind == Kind::OverlayPassthrough && step.outcome != ConfigurationStepOutcome::Succeeded;
    });
    if (passthroughPreservationFailed) requested.overlayPolicy.passthrough = false;
  }
  if (!nodeVerificationFailed(OverlayProperty::ResetPersistentState)) scalar(requested.overlayPolicy.reset, Kind::ResetPersistentState);
  std::erase_if(settings.volumeProtect, [&](const auto& item) { return succeeded(Kind::VolumeProtection, item.first); });
  std::erase_if(settings.volumeBindings, [&](const auto& item) { return succeeded(Kind::VolumeBinding, item.first); });
  for (auto* groups : {&settings.addFileExclusions, &settings.removeFileExclusions}) {
    const auto kind = groups == &settings.addFileExclusions ? Kind::AddFileExclusion : Kind::RemoveFileExclusion;
    for (auto& [target, paths] : *groups) std::erase_if(paths, [&](const auto& path) { return succeeded(kind, target + path); });
    std::erase_if(*groups, [](const auto& group) { return group.second.empty(); });
  }
  std::erase_if(settings.addRegistryExclusions, [&](const auto& path) { return succeeded(Kind::AddRegistryExclusion, path); });
  std::erase_if(settings.removeRegistryExclusions, [&](const auto& path) { return succeeded(Kind::RemoveRegistryExclusion, path); });
  return requested;
}

void stabilizeVolumeTargets(core::PendingChanges& changes, const Editors& editors, std::map<std::string, std::string>* letterCreationTargets = nullptr) {
  const auto editorFor = [&](const std::string& target) -> std::shared_ptr<VolumeConfigurationEditor> {
    const auto id = compat::parseVolumeId(target);
    for (const auto& editor : editors) {
      if (id ? compat::parseVolumeId(editor->volume().volumeName) == id : drive::normalize(editor->volume().driveLetter) == drive::normalize(target))
        return editor;
    }
    return {};
  };
  const auto identity = [&](const std::string& target) {
    const auto editor = editorFor(target);
    return editor ? compat::parseVolumeId(editor->volume().volumeName).value_or(target) : compat::parseVolumeId(target).value_or(target);
  };
  // A drive selector also chooses the default binding of a newly created
  // registration. Keep that part of the reviewed target when its owner is
  // stabilized to a GUID and may later appear under another letter.
  for (const auto& [target, protection] : changes.volumeProtect) {
    const auto editor = editorFor(target);
    if (protection && editor && !editor->status()->draft().hasConfiguration && !changes.volumeBindings.contains(target)) {
      changes.volumeBindings.emplace(target, editor->status()->draft().binding);
      if (letterCreationTargets && !compat::parseVolumeId(target) && editor->status()->draft().binding == core::VolumeBinding::DriveLetter) {
        if (const auto id = compat::parseVolumeId(editor->volume().volumeName)) letterCreationTargets->emplace(*id, drive::normalize(target));
      }
    }
  }
  const auto scalars = [&](auto& values) {
    auto stable = values;
    stable.clear();
    for (const auto& [target, value] : values) stable.insert_or_assign(identity(target), value);
    values = std::move(stable);
  };
  scalars(changes.volumeProtect);
  scalars(changes.volumeBindings);
  for (auto* groups : {&changes.addFileExclusions, &changes.removeFileExclusions}) {
    auto stable = *groups;
    stable.clear();
    for (const auto& [target, selections] : *groups) {
      const auto owner = identity(target);
      const auto editor = editorFor(target);
      auto& stored = stable[owner];
      for (const auto& path : selections) {
        const auto address = editor ? editor->files()->draft().fileAddress(QString::fromStdString(path)) : std::nullopt;
        stored.push_back(address && !address->volume.empty() ? paths::volumeFilePath(*address).toStdString() : path);
      }
      core::sortUniqueExclusions(stored);
    }
    *groups = std::move(stable);
  }
}
}  // namespace

// All configuration partitions share one commit/publication boundary. Each
// editor supplies only its own notifications through EditorUpdate.
ConfigurationEditSession::Publication::Publication(std::shared_ptr<State> owner)
    : state(std::move(owner)),
      volumeGeneration(state->volumeGeneration),
      observationGeneration(state->observationGeneration),
      global(state->globalEditor),
      policy(state->policy),
      registry(state->registryEditor),
      volumes(state->editors()),
      globalUpdate(global->beginUpdate()),
      policyUpdate(policy->beginUpdate()),
      registryUpdate(registry->beginUpdate()),
      maintenanceUpdate(state->maintenance->beginUpdate()) {
  volumeUpdates.reserve(volumes.size());
  for (const auto& volume : volumes) volumeUpdates.push_back(volume->beginUpdate());
}
void ConfigurationEditSession::Publication::resume() {
  globalUpdate.resume();
  policyUpdate.resume();
  registryUpdate.resume();
  maintenanceUpdate.resume();
  for (auto& update : volumeUpdates) update.resume();
}
void ConfigurationEditSession::Publication::publishAvailability() {
  const auto active = [&] { return state->active; };
  const auto current = [&] { return state->active && state->volumeGeneration == volumeGeneration; };
  if (!globalUpdate.publishAvailability(active) || !policyUpdate.publishAvailability(active) || !registryUpdate.publishAvailability(active)) return;
  for (auto& update : volumeUpdates)
    if (!update.publishAvailability(current)) break;
}
bool ConfigurationEditSession::Publication::publishSnapshot(bool maintenanceChanged) {
  const auto current = [&] { return state->active && state->volumeGeneration == volumeGeneration; };
  const auto observed = [&] { return state->active && state->observationGeneration == observationGeneration; };
  for (auto& update : volumeUpdates)
    if (!update.publishSnapshot(current)) break;
  if (!registryUpdate.publishSnapshot(observed) || !policyUpdate.publishSnapshot(observed) || !globalUpdate.publishSnapshot(observed)) return false;
  return !maintenanceChanged || maintenanceUpdate.publishSnapshot(observed);
}

ConfigurationEditSession::ConfigurationEditSession(uint32_t totalRamMb, QString systemDrive, DriveResolver resolveDrive,
                                                   std::shared_ptr<const FileBrowser> files, std::shared_ptr<OverlayMaintenanceEditor> maintenance)
    : m_state(std::make_shared<State>()) {
  const auto state = m_state;
  state->owner = this;
  state->maintenance = maintenance ? std::move(maintenance) : std::make_shared<OverlayMaintenanceEditor>();
  state->global = std::make_shared<GlobalConfigurationState>();
  state->globalEditor = std::make_shared<GlobalConfigurationEditor>(totalRamMb, state->global);
  state->registryEditor = std::make_shared<ExclusionEditor>(
      ExclusionEditor::Kind::Registry, ExclusionEditor::Dependencies{.state = std::shared_ptr<ExclusionDraft>(state->global, &state->global->registry)});
  state->systemDrive = std::move(systemDrive);
  state->resolveDrive = resolveDrive ? std::move(resolveDrive) : DriveResolver{[](const std::string& path) { return drive::split(path).letter; }};
  state->files = std::move(files);
  auto* global = state->globalEditor.get();
  auto* policy = state->policy.get();
  policy->setMaintenanceEditor(state->maintenance);
  QObject::connect(global, &GlobalConfigurationEditor::stateChanged, policy, [global, policy] { policy->setOverlayChanges(global->pendingOverlay()); });
  QObject::connect(global, &GlobalConfigurationEditor::availabilityChanged, policy,
                   [global, policy] { policy->setControlsEnabled(global->controlsEnabled()); });
  policy->setControlsEnabled(global->controlsEnabled());
  global->setDiskStorageStaged(state->maintenance->draft().storageVolume.has_value());
  QObject::connect(state->maintenance.get(), &OverlayMaintenanceEditor::pendingChanged, global,
                   [global, maintenance = state->maintenance.get()] { global->setDiskStorageStaged(maintenance->draft().storageVolume.has_value()); });
  const auto invalidate = [this] { ++m_state->editRevision; };
  connect(global, &GlobalConfigurationEditor::stateChanged, this, invalidate);
  connect(global, &GlobalConfigurationEditor::availabilityChanged, this, invalidate);
  connect(policy, &OverlayPolicyEditor::stateChanged, this, invalidate);
  connect(state->maintenance.get(), &OverlayMaintenanceEditor::stateChanged, this, invalidate);
  connect(state->registryEditor.get(), &ExclusionEditor::stateChanged, this, invalidate);
  connect(state->registryEditor.get(), &ExclusionEditor::editingAvailabilityChanged, this, invalidate);
  connect(global, &GlobalConfigurationEditor::pendingChanged, this, &ConfigurationEditSession::pendingChanged);
  connect(policy, &OverlayPolicyEditor::pendingChanged, this, &ConfigurationEditSession::pendingChanged);
  connect(state->registryEditor.get(), &ExclusionEditor::pendingChanged, this, &ConfigurationEditSession::pendingChanged);
  connect(state->maintenance.get(), &OverlayMaintenanceEditor::pendingChanged, this, &ConfigurationEditSession::pendingChanged);
  QObject::connect(state->maintenance.get(), &OverlayMaintenanceEditor::bulkProtectionChanged, state->maintenance.get(),
                   [weak = std::weak_ptr<State>(state)](const bool resetOverrides) {
                     if (const auto current = weak.lock()) updateBulkProtection(current, resetOverrides);
                   });
}
ConfigurationEditSession::~ConfigurationEditSession() {
  const auto state = m_state;
  state->active = false;
  ++state->volumeGeneration;
  state->resets.clear();
  // An in-progress reset may release its retained state after facade destruction,
  // but must not restore editing. Accepted imports retain their own editor lifetime.
  if (state->resetting) updateEditingAvailability(state, false);
}
const std::shared_ptr<GlobalConfigurationEditor>& ConfigurationEditSession::globalEditor() const { return m_state->globalEditor; }
const std::shared_ptr<ExclusionEditor>& ConfigurationEditSession::registryEditor() const { return m_state->registryEditor; }
const std::shared_ptr<GlobalConfigurationState>& ConfigurationEditSession::global() const { return m_state->global; }
const std::vector<std::shared_ptr<VolumeConfigurationState>>& ConfigurationEditSession::volumes() const { return m_state->volumes; }
const std::shared_ptr<OverlayPolicyEditor>& ConfigurationEditSession::overlayPolicyEditor() const { return m_state->policy; }
const std::shared_ptr<OverlayMaintenanceEditor>& ConfigurationEditSession::maintenanceEditor() const { return m_state->maintenance; }
ConfigurationChanges ConfigurationEditSession::pendingConfiguration() const {
  if (m_state->pendingRebase) {
    return {m_state->pendingRebase->settings, m_state->pendingRebase->overlayPolicy, m_state->maintenance->draft()};
  }
  return {pendingChanges(), m_state->policy->pendingChanges(), m_state->maintenance->draft()};
}
void ConfigurationEditSession::reconcileApplied(const ConfigurationChanges& requestedChanges, const ConfigurationApplyResult& result) {
  const auto state = m_state;
  const bool installedRebase = result.reconciliationRequired();
  if (installedRebase) {
    auto remaining = unfinishedChanges(requestedChanges, result);
    stabilizeVolumeTargets(remaining.settings, state->editors());
    state->pendingRebase = State::PendingRebase{std::move(remaining.settings), std::move(remaining.overlayPolicy)};
    updateEditingAvailability(state);
    if (!state->active) return;
  }
  if (result.observedOverlayMaintenance) {
    const auto& requested = requestedChanges.maintenance;
    OverlayMaintenanceChanges confirmed;
    const auto bulkConfirmed = [&](const bool enabled) {
      const auto matches = [enabled](const OverlayMaintenanceSnapshot& value) {
        return enabled ? value.bulkProtection.protectAll.satisfied == true : value.bulkProtection.unprotectAll.satisfied == true;
      };
      return matches(*result.observedOverlayMaintenance) || std::ranges::any_of(result.steps, [&](const auto& receipt) {
               const auto* maintenance = receipt.maintenanceDetail();
               return receipt.outcome == ConfigurationStepOutcome::Succeeded && maintenance && matches(maintenance->snapshot);
             });
    };
    const bool verificationFailed =
        std::ranges::any_of(result.steps, [](const auto& step) { return step.outcome == ConfigurationStepOutcome::VerificationFailed; });
    for (const auto& step : result.steps) {
      if (!step.operation || step.outcome != ConfigurationStepOutcome::Succeeded) continue;
      switch (step.operation->kind) {
        case ConfigurationOperationKind::OverlayStorage:
          if (!verificationFailed) confirmed.storageVolume = requested.storageVolume;
          break;
        case ConfigurationOperationKind::Horm:
          confirmed.hormEnabled = requested.hormEnabled;
          break;
        case ConfigurationOperationKind::FullCommit:
          confirmed.fullCommit = requested.fullCommit;
          break;
        case ConfigurationOperationKind::ProtectAllVolumes:
          if (bulkConfirmed(true)) confirmed.allVolumesProtected = requested.allVolumesProtected;
          break;
        case ConfigurationOperationKind::UnprotectAllVolumes:
          if (bulkConfirmed(false)) confirmed.allVolumesProtected = requested.allVolumesProtected;
          break;
        default:
          break;
      }
    }
    state->maintenance->reconcileAppliedDraft(confirmed, *result.observedOverlayMaintenance);
    if (!state->active) return;
  }
  if (installedRebase && state->active && state->owner) emit state->owner->pendingChanged();
}

void ConfigurationEditSession::updateBulkProtection(std::shared_ptr<State> state, const bool resetOverrides) {
  const auto bulk = state->maintenance->draft().allVolumesProtected;
  const auto snapshot = state->maintenance->snapshot();
  const auto editors = state->editors();
  const auto generation = state->volumeGeneration;
  for (const auto& editor : editors) {
    if (!state->active || state->volumeGeneration != generation) break;
    editor->setBulkProtection(volumeBulkProtection(snapshot, bulk, editor->volume().volumeName), resetOverrides);
  }
}

void ConfigurationEditSession::setEditingAllowed(const bool allowed) {
  const auto state = m_state;
  state->editingAllowed = allowed;
  updateEditingAvailability(state);
}
void ConfigurationEditSession::updateEditingAvailability(std::shared_ptr<State> state, const bool notify) {
  const bool allowed = state->active && state->editingAllowed && state->snapshotEditable && !state->resetting && !state->pendingRebase;
  Publication update(state);
  update.global->setControlsEnabled(allowed);
  update.policy->setControlsEnabled(update.global->controlsEnabled());
  const bool ordinaryAllowed = allowed && state->configurationRestriction == core::ConfigurationWriteRestriction::None;
  update.registry->setReadOnly(!ordinaryAllowed);
  for (const auto& volume : update.volumes) volume->setEditingAllowed(allowed);
  update.resume();
  if (notify) update.publishAvailability();
}

void ConfigurationEditSession::resetSnapshot(const core::UwfSnapshot& snapshot, const OverlayPolicySnapshot& policy, const SnapshotMode mode,
                                             std::function<void(const core::UwfSnapshot&)> afterInstall) {
  enqueueReset(m_state, {mode, snapshot, policy, std::move(afterInstall)});
}
void ConfigurationEditSession::enqueueReset(std::shared_ptr<State> state, Reset reset) {
  if (!state->active) return;
  state->resets.push_back(std::move(reset));
  ++state->volumeGeneration;
  ++state->observationGeneration;
  if (state->resetting) return;
  // Notifications may destroy the facade, replace volumes, or enqueue another
  // reset. Retain the state and publish only the current generation.
  state->resetting = true;
  const auto rebuildIdentityEditors = [&](const core::UwfSnapshot& snapshot, const std::optional<State::PendingRebase>& rebase) {
    for (const auto& editor : state->identityEditors) QObject::disconnect(editor.get(), nullptr, state->owner.data(), nullptr);
    state->identityEditors.clear();
    const auto addIdentityEditor = [&](std::string volumeName) {
      core::VolumeInfo identity{.driveLetter = {}, .volumeName = std::move(volumeName), .fileSystem = {}, .label = {}};
      auto editor = std::make_shared<VolumeConfigurationEditor>(std::move(identity), false);
      editor->setEditingAllowed(false);
      state->owner->trackVolumeEditor(*editor);
      state->identityEditors.push_back(std::move(editor));
    };
    for (const auto& record : snapshot.next.volumes) {
      const bool represented = std::ranges::any_of(
          state->volumeEditors, [&](const auto& editor) { return core::findVolumeConfiguration(snapshot.next, editor->volume()) == &record; });
      if (!represented) addIdentityEditor(record.volumeName);
    }
    if (!rebase || !snapshot.uwfAvailable) return;
    const auto ensureIdentity = [&](const std::string& target) {
      const auto id = compat::parseVolumeId(target);
      if (!id) return;
      const auto editors = state->editors();
      if (std::ranges::any_of(editors, [&](const auto& editor) { return compat::parseVolumeId(editor->volume().volumeName) == id; })) return;
      addIdentityEditor("Volume{" + *id + '}');
    };
    for (const auto& [target, value] : rebase->settings.volumeProtect) {
      (void)value;
      ensureIdentity(target);
    }
    for (const auto& [target, value] : rebase->settings.volumeBindings) {
      (void)value;
      ensureIdentity(target);
    }
    for (const auto* groups : {&rebase->settings.addFileExclusions, &rebase->settings.removeFileExclusions})
      for (const auto& [target, selections] : *groups) {
        (void)selections;
        ensureIdentity(target);
      }
  };
  const auto restoreRebasedChanges = [&](const State::PendingRebase& rebase, const SnapshotMode mode, const std::optional<uint32_t> preservedRequestedWarning,
                                         const std::map<std::string, std::string>& letterCreationTargets, Publication& update) {
    const auto& changes = rebase.settings;
    update.global->restoreChanges(changes.setFilterEnabled, changes.setOverlay, preservedRequestedWarning);
    update.policy->setOverlayChanges(update.global->pendingOverlay());
    if (mode != SnapshotMode::Rebase || state->pendingRebase) update.policy->restoreChanges(rebase.overlayPolicy);
    auto& draft = state->global->registry;
    for (const auto& path : changes.addRegistryExclusions) (void)draft.add(QString::fromStdString(path));
    for (const auto& path : changes.removeRegistryExclusions) (void)draft.remove(QString::fromStdString(path));
    if (changes.setPersistDomainSecretKey && changes.setPersistDomainSecretKey != draft.domainSecretKey.baseNext)
      draft.domainSecretKey.pendingNext = changes.setPersistDomainSecretKey;
    if (changes.setPersistTSCAL && changes.setPersistTSCAL != draft.tscal.baseNext) draft.tscal.pendingNext = changes.setPersistTSCAL;
    for (const auto& volume : update.volumes) {
      const auto id = compat::parseVolumeId(volume->volume().volumeName);
      const auto target = id.value_or(volume->volume().driveLetter);
      const auto protection = changes.volumeProtect.find(target);
      const auto binding = changes.volumeBindings.find(target);
      const auto added = changes.addFileExclusions.find(target);
      const auto removed = changes.removeFileExclusions.find(target);
      const auto letterTarget = id ? letterCreationTargets.find(*id) : letterCreationTargets.end();
      const bool keepLetterTarget = letterTarget != letterCreationTargets.end() && !volume->status()->draft().hasConfiguration &&
                                    drive::normalize(volume->volume().driveLetter) == letterTarget->second && binding != changes.volumeBindings.end() &&
                                    binding->second == core::VolumeBinding::DriveLetter;
      volume->restoreChanges({.protection = protection == changes.volumeProtect.end() ? std::nullopt : std::optional{protection->second},
                              .binding = keepLetterTarget || binding == changes.volumeBindings.end() ? std::nullopt : std::optional{binding->second},
                              .added = added == changes.addFileExclusions.end() ? std::vector<std::string>{} : added->second,
                              .removed = removed == changes.removeFileExclusions.end() ? std::vector<std::string>{} : removed->second,
                              .keepDriveLetterTarget = keepLetterTarget});
    }
  };
  while (state->active && !state->resets.empty()) {
    auto request = std::move(state->resets.front());
    state->resets.pop_front();
    const bool discardedPendingRebase = request.mode == SnapshotMode::Discard && state->pendingRebase.has_value();
    if (request.mode == SnapshotMode::Discard) state->pendingRebase.reset();
    auto rebase = state->pendingRebase;
    std::optional<uint32_t> preservedRequestedWarning;
    std::map<std::string, std::string> letterCreationTargets;
    if (request.mode == SnapshotMode::Rebase && !rebase) {
      if (state->global->available && state->globalEditor->draft().baselineOverlay.warningThresholdMb == request.snapshot.next.overlay.warningThresholdMb)
        preservedRequestedWarning = state->globalEditor->requestedWarningMb();
      auto pending = state->owner->pendingConfiguration();
      stabilizeVolumeTargets(pending.settings, state->editors(), &letterCreationTargets);
      rebase = State::PendingRebase{std::move(pending.settings), std::move(pending.overlayPolicy)};
    }
    const auto observationGeneration = state->observationGeneration;
    // Only a newer snapshot observation supersedes this reset; reentrant addVolume/clearVolumes
    // changes volumeGeneration without invalidating the dequeued snapshot.
    const auto observationCurrent = [&] { return state->active && state->observationGeneration == observationGeneration; };
    updateEditingAvailability(state);
    if (!observationCurrent()) continue;
    rebuildIdentityEditors(request.snapshot, rebase);
    Publication update(state);
    const auto& global = update.global;
    const auto& policy = update.policy;
    const auto& registry = update.registry;
    const auto& volumes = update.volumes;
    const bool discardMaintenance = request.mode == SnapshotMode::Discard && !state->maintenance->draft().empty();
    {
      auto& snapshot = request.snapshot;
      state->snapshotEditable = snapshot.uwfAvailable && snapshot.elevated && core::hormAllowsChanges(snapshot.runtime.hormEnabled);
      if (snapshot.uwfAvailable) global->reset(snapshot.next);
      global->setAvailable(snapshot.uwfAvailable);
      global->setOverlayConfigLocked(snapshot.uwfAvailable && snapshot.current.filter.enabled);
      if (!state->systemDrive.isEmpty()) {
        const auto systemDrive = state->systemDrive.toStdString();
        const auto* system = core::findVolumeConfiguration(snapshot.current, systemDrive);
        if (!snapshot.runtime.systemVolumeProtected && system) snapshot.runtime.systemVolumeProtected = system->isProtected;
        if (!system) system = core::findVolumeConfiguration(snapshot.next, systemDrive);
        if (system) {
          if (const auto id = compat::parseVolumeId(system->volumeName)) state->systemVolumeId = *id;
        }
      }
      if (state->systemVolumeId.empty()) {
        if (const auto& id = state->maintenance->snapshot().storage.systemVolumeId) {
          if (const auto parsed = compat::parseVolumeId(id->toStdString())) state->systemVolumeId = *parsed;
        }
      }
      // Every editor receives the same resolved SYSTEM observation. Missing
      // mount information remains unknown rather than implying no protection.
      auto mode = core::configurationModeState(snapshot);
      mode.runtime = request.policy.currentCommitState(mode.runtime);
      snapshot.runtime.currentOverlayFlags = mode.runtime.overlayFlags;
      state->configurationRestriction = core::configurationWriteRestriction(mode);
      global->setMode(mode);
      for (const auto& volume : volumes) {
        if (!state->systemVolumeId.empty()) volume->files()->setSystemVolumeIdentity(state->systemVolumeId);
        volume->applySnapshot(snapshot);
      }
      if (request.mode == SnapshotMode::Rebase && !state->pendingRebase)
        policy->rebaseBaseline(request.policy, snapshot);
      else
        policy->reset(request.policy, snapshot);
      if (discardMaintenance) state->maintenance->discardDraft();
      global->setDiskStorageStaged(state->maintenance->draft().storageVolume.has_value());
      updateBulkProtection(state);
      registry->setBaseline(toQStringList(snapshot.current.registryExclusions), toQStringList(snapshot.next.registryExclusions));
      registry->setPersistBaseline(snapshot.current.persistDomainSecretKey, snapshot.next.persistDomainSecretKey, snapshot.current.persistTSCAL,
                                   snapshot.next.persistTSCAL);
      bool clearedPendingRebase = discardedPendingRebase;
      if (rebase && snapshot.uwfAvailable) {
        restoreRebasedChanges(*rebase, request.mode, preservedRequestedWarning, letterCreationTargets, update);
        // An unavailable namespace does not establish a new UWF baseline.
        // Once an available snapshot arrives, reconcile pendingRebase even
        // under SnapshotMode::Rebase so editing does not stay locked.
        if (state->pendingRebase) {
          state->pendingRebase.reset();
          clearedPendingRebase = true;
        }
      }
      registry->refreshFileStagingConstraints();
      updateEditingAvailability(state, false);
      update.resume();
      if (request.afterInstall) request.afterInstall(snapshot);
      const bool published = update.publishSnapshot(discardMaintenance);
      if (clearedPendingRebase && state->active && state->owner && state->observationGeneration == observationGeneration) {
        emit state->owner->pendingChanged();
      }
      if (!published) continue;
    }
  }
  state->resetting = false;
  if (state->active) updateEditingAvailability(state);
}

void ConfigurationEditSession::trackVolumeEditor(VolumeConfigurationEditor& editor) {
  const auto changed = [this] { ++m_state->editRevision; };
  connect(&editor, &VolumeConfigurationEditor::pendingChanged, this, &ConfigurationEditSession::pendingChanged);
  connect(&editor, &VolumeConfigurationEditor::stateChanged, this, changed);
  connect(editor.status().get(), &VolumeStatusEditor::stateChanged, this, changed);
  connect(editor.status().get(), &VolumeStatusEditor::availabilityChanged, this, changed);
  connect(editor.files().get(), &ExclusionEditor::stateChanged, this, changed);
  connect(editor.files().get(), &ExclusionEditor::editingAvailabilityChanged, this, changed);
  connect(&editor.fileConflicts(), &FileStagingConflictPolicy::stagedEntriesChanged, this, changed);
}

std::shared_ptr<VolumeConfigurationEditor> ConfigurationEditSession::editVolume(const core::VolumeInfo& volume, bool hostsRegistry) {
  const auto state = m_state;
  if (!state->systemDrive.isEmpty() && drive::normalize(volume.driveLetter) == drive::normalize(state->systemDrive.toStdString())) {
    if (const auto id = compat::parseVolumeId(volume.volumeName)) state->systemVolumeId = *id;
  }
  auto editor = std::make_shared<VolumeConfigurationEditor>(
      volume, hostsRegistry, VolumeConfigurationEditor::Dependencies{.state = addVolume(volume), .registry = state->registryEditor, .files = state->files});
  editor->files()->setSystemDriveLetter(state->systemDrive);
  if (!state->systemVolumeId.empty()) editor->files()->setSystemVolumeIdentity(state->systemVolumeId);
  editor->setEditingAllowed(state->active && state->editingAllowed && state->snapshotEditable && !state->resetting && !state->pendingRebase);
  trackVolumeEditor(*editor);
  state->volumeEditors.push_back(editor);
  if (!state->systemVolumeId.empty()) {
    for (const auto& existing : state->editors()) existing->files()->setSystemVolumeIdentity(state->systemVolumeId);
  }
  updateBulkProtection(state);
  return editor;
}
std::shared_ptr<VolumeConfigurationState> ConfigurationEditSession::addVolume(const core::VolumeInfo& volume) {
  const auto state = m_state;
  auto result = std::make_shared<VolumeConfigurationState>(volume);
  ++state->volumeGeneration;
  state->volumes.push_back(result);
  return result;
}
void ConfigurationEditSession::clearVolumes() {
  const auto state = m_state;
  ++state->volumeGeneration;
  const auto volumeGeneration = state->volumeGeneration;
  auto volumes = state->editors();
  state->volumeEditors.clear();
  state->identityEditors.clear();
  for (const auto& volume : volumes) QObject::disconnect(volume.get(), nullptr, this, nullptr);
  state->volumes.clear();
  std::vector<VolumeConfigurationEditor::Update> updates;
  updates.reserve(volumes.size());
  for (const auto& volume : volumes) updates.push_back(volume->beginUpdate());
  for (const auto& volume : volumes) volume->setEditingAllowed(false);
  for (auto& update : updates) update.resume();
  const auto current = [&] { return state->active && state->volumeGeneration == volumeGeneration; };
  for (auto& update : updates)
    if (!update.publishAvailability(current)) break;
}

core::PendingChanges ConfigurationEditSession::pendingChanges() const {
  const auto state = m_state;
  if (state->pendingRebase) return state->pendingRebase->settings;
  core::PendingChanges changes;
  if (state->global->available) {
    changes.setFilterEnabled = state->global->draft.pendingFilterEnabled();
    changes.setOverlay = state->global->draft.pendingOverlay();
    changes.addRegistryExclusions = sortedPaths(state->global->registry.added());
    changes.removeRegistryExclusions = sortedPaths(state->global->registry.removed());
    changes.setPersistDomainSecretKey = state->global->registry.domainSecretKey.pendingNext;
    changes.setPersistTSCAL = state->global->registry.tscal.pendingNext;
  }
  const auto appendVolume = [&](const VolumeConfigurationDraft& draft, const ExclusionDraft& files, const std::string& letter) {
    if (draft.protectionTarget.empty()) return;
    // The bulk command creates this registration by GUID. Its later exceptions belong to that identity even if its drive letter changes.
    const bool bulkCreates = !draft.hasConfiguration && draft.bulkProtection.confirmed() == true;
    const auto& target = bulkCreates ? draft.bulkProtection.memberId : draft.protectionTarget;
    const auto targetId = compat::parseVolumeId(target);
    const auto address = (targetId && bulkCreates) ? paths::volumeFilePath({*targetId, {}}).toStdString() : letter;
    if (const auto protection = draft.pendingProtection()) changes.volumeProtect[target] = *protection;
    if (const auto binding = draft.pendingBinding()) changes.volumeBindings[target] = *binding;
    if (const auto paths = fileOperationPaths(files, files.added(), address); !paths.empty()) {
      auto& added = changes.addFileExclusions[target];
      added.insert(added.end(), paths.begin(), paths.end());
    }
    if (const auto paths = fileOperationPaths(files, files.removed(), address); !paths.empty()) {
      auto& removed = changes.removeFileExclusions[target];
      removed.insert(removed.end(), paths.begin(), paths.end());
    }
  };
  for (const auto& volume : state->volumes)
    if (volume->supported) appendVolume(volume->draft, volume->files, volume->driveLetter);
  for (const auto& editor : state->identityEditors) appendVolume(editor->status()->draft(), editor->files()->draft(), {});
  // Group after all editors have contributed: both address aliases and repeated
  // projections of one volume must dispatch each exact provider pattern once.
  for (auto* groups : {&changes.addFileExclusions, &changes.removeFileExclusions})
    for (auto& [volume, paths] : *groups) {
      (void)volume;
      core::sortUniqueExclusions(paths);
    }
  return changes;
}
}  // namespace uwf::app

#include "moc_ConfigurationEditSession.cpp"
