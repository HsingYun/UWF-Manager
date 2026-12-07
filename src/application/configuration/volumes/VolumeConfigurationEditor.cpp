// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/volumes/VolumeConfigurationEditor.h"

#include <utility>

#include "domain/uwf/contracts/Types.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/paths/DriveLetter.h"
#include "foundation/text/StringUtil.h"

namespace uwf::app {
namespace {
QStringList fileExclusions(const core::SessionSnapshot& snapshot, const core::VolumeRecord* volume) {
  if (!volume) return {};
  const auto found = snapshot.fileExclusions.find(volume->volumeName);
  return found == snapshot.fileExclusions.end() ? QStringList{} : toQStringList(found->second);
}
void updateFileTarget(const std::shared_ptr<VolumeConfigurationState>& state, ExclusionEditor& files) {
  const auto& draft = state->draft;
  files.setFileAddTargetAvailable(draft.hasPlannedConfiguration());
}
}  // namespace

QString VolumeConfigurationEditor::volumeIdentity(const core::VolumeInfo& volume) {
  return volume.volumeName.empty() ? QString::fromStdString(volume.driveLetter).toUpper() : QString::fromStdString(core::volumeIdentity(volume.volumeName));
}

QString VolumeConfigurationEditor::configurationVolumeId() const {
  return m_snapshot.next ? QString::fromStdString(compat::parseVolumeId(m_snapshot.next->volumeName).value_or(std::string{})) : QString{};
}

VolumeConfigurationEditor::CommitEligibility VolumeConfigurationEditor::commitEligibility(const bool hostAllowed) const {
  CommitEligibility result;
  if (m_volume.driveLetter.empty()) return result;
  result.globalFilterOn = m_snapshot.mode.filterEnabled == true;
  result.volumeProtection = supportsProtection() ? m_snapshot.currentProtection : std::optional<bool>{false};
  result.hasRegistry = static_cast<bool>(m_registry);
  result.supportsFileOperations = supportsFileOperations();
  result.isNtfs = equalAsciiInsensitive(m_volume.fileSystem, "NTFS");
  // Execution rejects known restrictions and retains the provider's final
  // checks. The UI must additionally have evidence that its mode permits commit.
  result.runtimeMode = core::evaluateCommitRuntimeMode(m_snapshot.mode.runtime);
  const bool confirmedProtected = result.volumeProtection == true;
  const bool maintenanceAllowed = hostAllowed && maintenanceEditingAllowed() && result.globalFilterOn && confirmedProtected;
  result.files = maintenanceAllowed && result.supportsFileOperations && core::allowsExplicitCommit(result.runtimeMode);
  result.registry = maintenanceAllowed && result.hasRegistry && core::allowsExplicitCommit(result.runtimeMode);
  result.registryDeletion = maintenanceAllowed && result.hasRegistry && core::allowsRegistryDeletion(result.runtimeMode);
  result.overlay = m_snapshot.available && m_snapshot.elevated && result.isNtfs && result.globalFilterOn && confirmedProtected;
  return result;
}

VolumeConfigurationEditor::VolumeConfigurationEditor(core::VolumeInfo volume, const bool hostsRegistry, Dependencies dependencies)
    : m_volume(std::move(volume)) {
  m_state = dependencies.state ? std::move(dependencies.state) : std::make_shared<app::VolumeConfigurationState>(m_volume);
  m_state->conflicts.setVolumeIdentity(driveLetter(), m_volume.volumeName);
  m_status = std::make_shared<VolumeStatusEditor>(m_state);
  // Provider-relative paths on an unlettered volume have no filesystem
  // address in this editor. Do not inspect the same spelling on another drive.
  if (m_state->identityOnly) dependencies.files.reset();
  m_files = std::make_shared<ExclusionEditor>(
      ExclusionEditor::Kind::File,
      ExclusionEditor::Dependencies{
          .state = std::shared_ptr<app::ExclusionDraft>(m_state, &m_state->files), .conflicts = &m_state->conflicts, .files = std::move(dependencies.files)});
  m_files->setDriveLetter(driveLetter());
  m_files->setFileVolumeIdentity(m_volume.volumeName);
  connect(m_status.get(), &VolumeStatusEditor::stateChanged, m_files.get(), [state = m_state, files = m_files.get()] { updateFileTarget(state, *files); });
  updateFileTarget(m_state, *m_files);
  if (!m_state->supported) m_status->setUnsupported();
  m_files->setReadOnly(!m_state->supported || !core::supportsFileOverlayOperations(m_volume.support));
  if (hostsRegistry && !m_volume.driveLetter.empty()) {
    m_ownsRegistry = dependencies.registry == nullptr;
    m_registry = dependencies.registry ? std::move(dependencies.registry) : std::make_shared<ExclusionEditor>(ExclusionEditor::Kind::Registry);
    if (m_ownsRegistry) connect(m_registry.get(), &ExclusionEditor::pendingChanged, this, &VolumeConfigurationEditor::pendingChanged);
  }
  connect(m_files.get(), &ExclusionEditor::pendingChanged, this, &VolumeConfigurationEditor::pendingChanged);
  connect(m_status.get(), &VolumeStatusEditor::pendingChanged, this, &VolumeConfigurationEditor::pendingChanged);
}

VolumeConfigurationEditor::Update::Update(VolumeConfigurationEditor& editor)
    : EditorSignalScope(editor, {editor.m_status.get(), editor.m_files.get(), editor.m_ownsRegistry ? editor.m_registry.get() : nullptr}),
      m_status(editor.m_status),
      m_files(editor.m_files),
      m_registry(editor.m_ownsRegistry ? editor.m_registry : nullptr),
      m_supported(editor.m_volume.driveLetter.empty() || core::supportsVolumeProtection(editor.m_volume.support)),
      m_publishStatus(m_supported || m_status->draft().supported || m_status->draft().hasTarget),
      m_statusAvailability(*m_status),
      m_fileAvailability(*m_files),
      m_registryReadOnly(m_registry && m_registry->readOnly()),
      m_editingAllowed(editor.m_editingAllowed) {}
bool VolumeConfigurationEditor::Update::publishDraft(const bool statusChanged, const bool filesChanged, const std::function<bool()>& guard) {
  if (statusChanged && !publish(guard, m_status.get(), &VolumeStatusEditor::stateChanged, &VolumeStatusEditor::pendingChanged)) return false;
  if (filesChanged && !publish(guard, m_files.get(), &ExclusionEditor::stateChanged, &ExclusionEditor::pendingChanged)) return false;
  return publishAvailability(guard);
}
bool VolumeConfigurationEditor::Update::publishSnapshot(const std::function<bool()>& guard) {
  if (m_publishStatus && !publish(guard, m_status.get(), &VolumeStatusEditor::stateChanged, &VolumeStatusEditor::availabilityChanged)) return false;
  const auto publishExclusions = [&](ExclusionEditor* editor) {
    return publish(guard, editor, &ExclusionEditor::baselineChanged, &ExclusionEditor::stateChanged, &ExclusionEditor::pendingChanged);
  };
  if (m_supported && !publishExclusions(m_files.get())) return false;
  if (m_registry && !publishExclusions(m_registry.get())) return false;
  if (m_fileAvailability.changed(*m_files) && !publish(guard, m_files.get(), &ExclusionEditor::editingAvailabilityChanged)) return false;
  if (m_registry && m_registryReadOnly != m_registry->readOnly() && !publish(guard, m_registry.get(), &ExclusionEditor::editingAvailabilityChanged))
    return false;
  return publish(guard, m_editor.data(), &VolumeConfigurationEditor::stateChanged);
}
bool VolumeConfigurationEditor::Update::publishAvailability(const std::function<bool()>& guard) {
  if (!current(guard)) return false;
  bool changed = false;
  if (m_statusAvailability.changed(*m_status)) {
    changed = true;
    if (!publish(guard, m_status.get(), &VolumeStatusEditor::availabilityChanged)) return false;
  }
  if (m_fileAvailability.changed(*m_files)) {
    changed = true;
    if (!publish(guard, m_files.get(), &ExclusionEditor::editingAvailabilityChanged)) return false;
  }
  if (m_registry && m_registryReadOnly != m_registry->readOnly()) {
    changed = true;
    if (!publish(guard, m_registry.get(), &ExclusionEditor::editingAvailabilityChanged)) return false;
  }
  return (!changed && m_editingAllowed == m_editor->m_editingAllowed) || publish(guard, m_editor.data(), &VolumeConfigurationEditor::stateChanged);
}

void VolumeConfigurationEditor::setEditingAllowed(const bool allowed) {
  if (m_editingAllowed == allowed) return;
  auto update = beginUpdate();
  m_editingAllowed = allowed;
  updateEditingAvailability();
  update.resume();
  (void)update.publishAvailability();
}

void VolumeConfigurationEditor::updateEditingAvailability() {
  const bool allowed =
      m_editingAllowed && m_snapshot.editable && core::configurationWriteRestriction(m_snapshot.mode) == core::ConfigurationWriteRestriction::None;
  m_status->setControlsEnabled(allowed);
  m_files->setReadOnly(!allowed || !core::supportsFileOverlayOperations(m_volume.support));
  if (m_registry && m_ownsRegistry) m_registry->setReadOnly(!allowed);
}

void VolumeConfigurationEditor::applySnapshot(const core::UwfSnapshot& snapshot) {
  auto update = beginUpdate();
  const bool supported = m_volume.driveLetter.empty() || core::supportsVolumeProtection(m_volume.support);
  {
    // The facade and all child editors form one observation. Complete their
    // state before notifying any receiver, which may replace or release them.
    m_snapshot.available = snapshot.uwfAvailable;
    m_snapshot.unavailableReason = QString::fromStdString(snapshot.unavailableReason);
    m_snapshot.elevated = snapshot.elevated;
    m_snapshot.mode = core::configurationModeState(snapshot);
    // Protection and exclusion settings can address a registered GUID directly.
    m_snapshot.editable = m_state->supported && snapshot.uwfAvailable && snapshot.elevated && core::hormAllowsChanges(m_snapshot.mode.runtime.hormEnabled);
    const auto* current = supported ? core::findVolumeConfiguration(snapshot.current, m_volume) : nullptr;
    const auto* next = supported ? core::findVolumeConfiguration(snapshot.next, m_volume) : nullptr;
    // Cached records remain the editors' baseline, but an unavailable provider
    // cannot establish the volume's currently observed protection state.
    m_snapshot.current = snapshot.uwfAvailable && current ? std::optional<core::VolumeRecord>(*current) : std::nullopt;
    m_snapshot.next = snapshot.uwfAvailable && next ? std::optional<core::VolumeRecord>(*next) : std::nullopt;
    m_snapshot.currentProtection = snapshot.uwfAvailable && supported ? core::sessionVolumeProtection(snapshot.current, m_volume) : std::nullopt;
    m_state->draft.protectionTarget = core::volumeConfigurationTarget(next, m_volume);
    if (supported) {
      const bool currentBaselineKnown = m_snapshot.currentProtection.has_value();
      const bool nextBaselineKnown = core::sessionVolumeProtection(snapshot.next, m_volume).has_value();
      m_status->reset({.current = current, .next = next, .available = snapshot.uwfAvailable, .physical = &m_volume, .nextBaselineKnown = nextBaselineKnown});
      const auto* owned = current ? current : next;
      m_files->setFileVolumeIdentity(owned ? owned->volumeName : m_volume.volumeName);
      m_files->setProviderBaseline(fileExclusions(snapshot.current, current), fileExclusions(snapshot.next, next),
                                   {.current = currentBaselineKnown, .next = nextBaselineKnown});
    } else {
      m_status->setUnsupported();
      m_files->setReadOnly(true);
    }
    if (m_registry && m_ownsRegistry) {
      m_registry->setBaseline(toQStringList(snapshot.current.registryExclusions), toQStringList(snapshot.next.registryExclusions));
      m_registry->setPersistBaseline(snapshot.current.persistDomainSecretKey, snapshot.next.persistDomainSecretKey, snapshot.current.persistTSCAL,
                                     snapshot.next.persistTSCAL);
    }
    if (supported) {
      const auto* displayed = current ? current : next;
      if (displayed && !displayed->volumeName.empty() && m_volume.volumeName.empty()) m_volume.volumeName = displayed->volumeName;
    }
    m_state->conflicts.setVolumeIdentity(driveLetter(), m_volume.volumeName);
    updateFileTarget(m_state, *m_files);
    updateEditingAvailability();
  }
  update.resume();
  (void)update.publishSnapshot();
}

bool VolumeConfigurationEditor::importProtect(const bool value, const QString& target) {
  if (!m_state->supported) return false;
  std::optional<std::string> explicitTarget;
  if (!target.isEmpty()) {
    std::string selector;
    if (const auto id = compat::parseVolumeId(target.toStdString())) {
      const auto expected = m_snapshot.next ? compat::parseVolumeId(m_snapshot.next->volumeName) : compat::parseVolumeId(m_volume.volumeName);
      if (!expected || *id != *expected) return false;
      selector = *id;
    } else {
      selector = drive::normalize(target.toStdString());
      if (selector.empty() || selector != drive::normalize(m_volume.driveLetter)) return false;
    }
    if (!m_state->draft.hasConfiguration) explicitTarget = std::move(selector);
  }
  const bool changed = m_status->editProtection(value, std::move(explicitTarget));
  if (changed) updateFileTarget(m_state, *m_files);
  return changed;
}

void VolumeConfigurationEditor::setBulkProtection(const VolumeBulkProtection& value, const bool resetOverrides) {
  const auto state = m_state;
  const auto files = m_files;
  const auto status = m_status;
  status->setBulkProtection(value, resetOverrides);
  // Session resets block child signals while committing the shared draft.
  updateFileTarget(state, *files);
}

void VolumeConfigurationEditor::restoreChanges(const PendingChanges& changes) {
  auto update = beginUpdate();
  if (changes.keepDriveLetterTarget && !m_volume.driveLetter.empty()) {
    m_state->draft.hasTarget = true;
    m_state->draft.protectionTarget = drive::normalize(m_volume.driveLetter);
  } else if (const auto id = compat::parseVolumeId(m_volume.volumeName);
             id && (changes.protection || changes.binding || !changes.added.empty() || !changes.removed.empty())) {
    m_state->draft.hasTarget = true;
    m_state->draft.protectionTarget = *id;
  }
  m_state->draft.requestedProtection = m_state->draft.protectionOverride(changes.protection);
  if (changes.binding) m_state->draft.binding = *changes.binding;
  const auto displayPath = [&](const std::string& path) {
    const auto text = QString::fromStdString(path);
    const auto address = paths::resolveVolumeFilePath(text);
    return address && !m_volume.driveLetter.empty() && compat::parseVolumeId(m_volume.volumeName) == std::optional{address->volume}
               ? driveLetter() + address->relativePath
               : text;
  };
  for (const auto& path : changes.added) (void)m_state->files.add(displayPath(path));
  for (const auto& path : changes.removed) (void)m_state->files.restoreRemoved(displayPath(path));
  updateFileTarget(m_state, *m_files);
  update.resume();
  (void)update.publishSnapshot();
}

app::ExclusionImportOutcome VolumeConfigurationEditor::importAddFileExclusion(const QString& path) {
  if (!core::supportsFileOverlayOperations(m_volume.support)) return app::ExclusionImportOutcome::RejectedNotOnVolume;
  if (!editingAllowed()) return app::ExclusionImportOutcome::RejectedReadOnly;
  return m_files->importAdd(path);
}
app::ExclusionImportOutcome VolumeConfigurationEditor::importRemoveFileExclusion(const QString& path) {
  if (!core::supportsFileOverlayOperations(m_volume.support)) return app::ExclusionImportOutcome::RejectedNotOnVolume;
  if (!editingAllowed()) return app::ExclusionImportOutcome::RejectedReadOnly;
  if (!m_files->nextBaselineKnown()) return app::ExclusionImportOutcome::RejectedUnknownBaseline;
  return m_files->importRemove(path);
}

}  // namespace uwf::app

#include "moc_VolumeConfigurationEditor.cpp"
