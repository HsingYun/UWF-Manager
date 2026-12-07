// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/configuration/OverlayMaintenanceViewModel.h"

#include <QPointer>
#include <algorithm>
#include <exception>
#include <stdexcept>
#include <utility>

#include "application/configuration/editing/OverlayPolicyEditor.h"
#include "application/localization/ConfigurationModeText.h"
#include "application/localization/HormText.h"
#include "application/localization/OverlayTypeText.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "presentation/viewmodels/common/PresentationText.h"
#include "presentation/viewmodels/configuration/MaintenanceValidationText.h"

namespace uwf::presentation {
OverlayMaintenanceViewModel::OverlayMaintenanceViewModel(std::shared_ptr<app::OverlayMaintenanceActions> actions,
                                                         std::shared_ptr<app::OverlayMaintenanceEditor> editor, QObject* parent)
    : QObject(parent), m_actions(std::move(actions)), m_editor(editor ? std::move(editor) : std::make_shared<app::OverlayMaintenanceEditor>()), m_task(this) {
  if (!m_actions) throw std::invalid_argument("Overlay maintenance requires actions");
  bindEditor();
}
OverlayMaintenanceViewModel::OverlayMaintenanceViewModel(std::shared_ptr<app::OverlayMaintenanceEditor> draft,
                                                         std::shared_ptr<OverlayMaintenanceViewModel> source, std::weak_ptr<app::OverlayPolicyEditor> policy)
    : m_editor(std::move(draft)), m_source(std::move(source)), m_policy(std::move(policy)), m_task(this) {
  if (!m_editor || !m_source) throw std::invalid_argument("A maintenance draft presentation requires an editor and observation source");
  bindEditor();
}
void OverlayMaintenanceViewModel::bindEditor() {
  if (const auto policy = m_policy.lock()) connect(policy.get(), &app::OverlayPolicyEditor::stateChanged, this, &OverlayMaintenanceViewModel::stateChanged);
  connect(m_editor.get(), &app::OverlayMaintenanceEditor::stateChanged, this, &OverlayMaintenanceViewModel::stateChanged);
  connect(m_editor.get(), &app::OverlayMaintenanceEditor::pendingChanged, this, &OverlayMaintenanceViewModel::pendingChanged);
  if (m_source) {
    connect(m_source.get(), &OverlayMaintenanceViewModel::busyChanged, this, [this] {
      const QPointer self(this);
      emit busyChanged();
      if (self && busy()) emit stateChanged();
    });
    connect(m_source.get(), &OverlayMaintenanceViewModel::refreshFinished, this, &OverlayMaintenanceViewModel::refreshFinished);
  } else {
    connect(m_editor.get(), &app::OverlayMaintenanceEditor::receiptApplied, this, [this] {
      ++m_readRevision;
      m_detailsObserved = !m_editor->observationFailed();
      if (m_task.isRunning()) {
        m_task.cancel();
        emit busyChanged();
      }
    });
  }
}
std::shared_ptr<OverlayMaintenanceViewModel> OverlayMaintenanceViewModel::editDraft(std::shared_ptr<OverlayMaintenanceViewModel> source,
                                                                                    std::shared_ptr<app::OverlayMaintenanceEditor> draft,
                                                                                    std::weak_ptr<app::OverlayPolicyEditor> policy) {
  if (!source) throw std::invalid_argument("A maintenance draft edit requires a source");
  if (!draft) draft = app::OverlayMaintenanceEditor::editDraft(source->editor());
  if (policy.expired()) policy = source->m_policy;
  return std::shared_ptr<OverlayMaintenanceViewModel>(new OverlayMaintenanceViewModel(std::move(draft), std::move(source), std::move(policy)));
}
QString OverlayMaintenanceViewModel::issueText(const app::OverlayMaintenanceEditor::Restriction restriction) const {
  if (const auto* horm = std::get_if<app::HormIssue>(&restriction.reason))
    return *horm == app::HormIssue::HibernationUnavailable ? hibernationStateText() : app::hormIssueText(*horm);
  if (const auto* planIssue = std::get_if<app::MaintenancePlanIssue>(&restriction.reason)) {
    if (*planIssue == app::MaintenancePlanIssue::BatchProtectionUnsupported)
      return PresentationText::tr("Bulk volume protection is not available on this system.");
    return maintenanceValidationText(*planIssue);
  }
  const auto* editIssue = std::get_if<app::OverlayMaintenanceEditor::EditIssue>(&restriction.reason);
  if (!editIssue) return {};
  using EditIssue = app::OverlayMaintenanceEditor::EditIssue;
  switch (*editIssue) {
    case EditIssue::DraftChanged:
      return PresentationText::tr("The configuration has changed. Close and reopen this dialog before editing.");
    case EditIssue::AdministratorRequired:
      return PresentationText::tr("Administrator privileges are required.");
    case EditIssue::SnapshotRequired:
      return PresentationText::tr("Read the current UWF state first.");
    case EditIssue::WritesBlocked:
      return PresentationText::tr("Configuration changes are temporarily unavailable.");
    case EditIssue::FullCommitStarted:
      return PresentationText::tr("Full volume commit mode is already enabled. Restart before using it again.");
    case EditIssue::ProtectionUnknown:
      return PresentationText::tr("The current protection mode could not be read. Refresh the state.");
    case EditIssue::CommitStateUnknown:
      return PresentationText::tr("The commit or HORM state is unknown. Refresh before continuing.");
    case EditIssue::NoEligibleStorageVolume:
      return PresentationText::tr("No suitable storage volume is available. Refresh the volume list.");
    case EditIssue::HormRequiresRestart:
      return PresentationText::tr("Restart and read the current state before enabling HORM again.");
    case EditIssue::BulkProtectionRequiresRestart:
      return PresentationText::tr("Disable HORM and restart before changing volume protection.");
    case EditIssue::ConfigurationNotPersistent:
      return app::configurationModeRestrictionText(core::ConfigurationWriteRestriction::RomVolatile);
    case EditIssue::ConfigurationPersistenceUnverifiable:
      return app::configurationModeRestrictionText(core::ConfigurationWriteRestriction::RomUnverifiable);
  }
  return {};
}
QString OverlayMaintenanceViewModel::restrictionText(const app::OverlayMaintenanceEditor::Restriction restriction) const {
  if (busy()) return PresentationText::tr("An operation is in progress. Please wait.");
  return issueText(restriction);
}
QString OverlayMaintenanceViewModel::fullCommitLabel() const {
  if (snapshot().runtime.fullCommitActive()) return PresentationText::tr("Full volume commit mode (enabled until restart)");
  if (draft().fullCommit) return PresentationText::tr("Full volume commit (pending apply)");
  return PresentationText::tr("Full volume commit");
}

QString OverlayMaintenanceViewModel::storageLocationText(const app::OverlayStorageLocation& location) {
  const auto name = location.driveLetter.isEmpty() ? location.volumeId.value_or(QString{}) : location.driveLetter;
  switch (location.origin) {
    case app::OverlayStorageOrigin::NotUsed:
      return PresentationText::tr("Not using a Disk overlay");
    case app::OverlayStorageOrigin::SystemDriveDefault:
      return name.isEmpty() ? PresentationText::tr("Unknown") : PresentationText::tr("System drive default (%1)").arg(name);
    case app::OverlayStorageOrigin::ConfiguredMarker:
      return name.isEmpty() ? PresentationText::tr("Unknown") : name;
    default:
      return PresentationText::tr("Unknown");
  }
}

QString OverlayMaintenanceViewModel::storageLocationError(const app::OverlayStorageLocation& location) {
  QString reason;
  switch (location.issue) {
    case app::OverlayStorageIssue::None:
      break;
    case app::OverlayStorageIssue::ObservationUnavailable:
      reason = PresentationText::tr("The configured storage location could not be read.");
      break;
    case app::OverlayStorageIssue::OverlayTypeUnknown:
      reason = PresentationText::tr("The Disk overlay type could not be established.");
      break;
    case app::OverlayStorageIssue::MarkerUnavailable:
      reason = PresentationText::tr("A configured storage marker could not be read.");
      break;
    case app::OverlayStorageIssue::MultipleHosts:
      reason = PresentationText::tr("More than one storage volume has a nonzero marker.");
      break;
    case app::OverlayStorageIssue::SystemDriveUnavailable:
      reason = PresentationText::tr("The system drive could not be identified.");
      break;
  }
  if (!reason.isEmpty() && !location.diagnostics.isEmpty()) reason += u'\n';
  return reason + location.diagnostics;
}

QString OverlayMaintenanceViewModel::currentOverlayTypeText() const {
  return app::overlayTypeText(core::overlayTypeFromValue(snapshot().policy.current.overlayType.observedValue()));
}

QString OverlayMaintenanceViewModel::storageTargetTypeText() const {
  const auto disk = app::overlayTypeText(core::OverlayType::Disk);
  const auto target = core::overlayTypeFromValue(snapshot().policy.next.overlayType.observedValue());
  return target == core::OverlayType::Disk ? disk : PresentationText::tr("%1 → %2").arg(app::overlayTypeText(target), disk);
}

QString OverlayMaintenanceViewModel::hibernationStateText() const {
  if (!snapshot().horm.hibernationCapabilities) return PresentationText::tr("Unable to read");
  const auto& capabilities = *snapshot().horm.hibernationCapabilities;
  if (!capabilities.systemS4) return PresentationText::tr("Hibernation is not supported");
  if (!capabilities.hiberFilePresent || capabilities.fileType == app::HibernationFileType::None) return PresentationText::tr("Hibernation is not enabled");
  if (capabilities.fileType == app::HibernationFileType::Reduced) return PresentationText::tr("Fast startup only");
  if (capabilities.fileType != app::HibernationFileType::Full) return PresentationText::tr("Unable to read");
  return PresentationText::tr("Met");
}

std::vector<OverlayMaintenanceViewModel::BlockedVolumeRow> OverlayMaintenanceViewModel::hormBlockedVolumes() const {
  std::vector<BlockedVolumeRow> rows;
  rows.reserve(snapshot().horm.blockedVolumes.size());
  for (const auto& volume : snapshot().horm.blockedVolumes) {
    const bool unnamed = volume.name.isEmpty();
    rows.push_back({volume.volumeId, unnamed ? PresentationText::tr("Partition") : volume.name, unnamed ? volume.volumeId : QString{}});
  }
  return rows;
}
OverlayMaintenanceViewModel::FullCommitState OverlayMaintenanceViewModel::fullCommitState() const {
  FullCommitState state;
  state.label = fullCommitLabel();
  state.pending = draft().fullCommit && !snapshot().runtime.fullCommitActive();
  state.available = state.pending || canFullCommit();
  state.hint =
      state.available ? PresentationText::tr("Save changes on all protected volumes. Review the effects before continuing.") : fullCommitDisabledReason();
  const auto reason = fullCommitDisabledReason();
  state.note = reason.isEmpty() ? PresentationText::tr("Save changes on all protected volumes") : reason;
  return state;
}
std::optional<OverlayMaintenanceViewModel::RuntimeNotice> OverlayMaintenanceViewModel::runtimeNotice() const {
  if (snapshot().runtime.fullCommitActive())
    return RuntimeNotice{fullCommitLabel(),
                         PresentationText::tr("Full volume commit mode remains enabled until restart. New changes are saved directly. "
                                              "Individual commits remain unavailable."),
                         NoticeTone::Accent};
  if (draft().fullCommit)
    return RuntimeNotice{fullCommitLabel(), PresentationText::tr("Full volume commit is pending. It will start only after you confirm Review and apply."),
                         NoticeTone::Accent};
  if (restartRequired() || snapshot().runtime.hormTransitionPending())
    return RuntimeNotice{
        {},
        PresentationText::tr(
            "HORM is disabled. Automatic staged-file commits are paused until restart. Manual operations follow the current UWF capabilities."),
        NoticeTone::Warning};
  if (hormActive())
    return RuntimeNotice{
        QStringLiteral("HORM · ") + PresentationText::tr("Enabled"),
        PresentationText::tr("HORM is active. UWF settings and individual commits are unavailable. Disable HORM and restart before changing them.")};
  return {};
}
OverlayMaintenanceViewModel::PanelState OverlayMaintenanceViewModel::panelState() const {
  PanelState state;
  const auto& observed = snapshot();
  const auto& pending = draft();
  const auto displayVolume = [&observed](const QString& id) {
    if (observed.storage.volumes)
      for (const auto& volume : *observed.storage.volumes)
        if (app::sameVolumeId(volume.id, id) && !volume.driveLetter.isEmpty()) return volume.driveLetter;
    return id;
  };
  state.busy = busy();
  const bool awaitingInitialSnapshot = state.busy && !hasSnapshot();
  state.hormActive = hormActive();
  state.storageStatus = PresentationText::tr("Current: %1").arg(storageLocationText(observed.storage.current));
  state.storageStatus += u'\n' + PresentationText::tr("Next startup: %1").arg(storageLocationText(observed.storage.next));
  if (pending.storageVolume) state.storageStatus += u'\n' + PresentationText::tr("Draft: %1 · apply required").arg(displayVolume(*pending.storageVolume));
  if (awaitingInitialSnapshot) state.storageStatus = PresentationText::tr("Reading state…");
  const auto currentHorm = awaitingInitialSnapshot                    ? PresentationText::tr("Reading state…")
                           : !observed.capabilities.horm.canAttempt() ? PresentationText::tr("Not supported")
                           : !observed.runtime.hormEnabled            ? PresentationText::tr("State unknown")
                           : *observed.runtime.hormEnabled            ? PresentationText::tr("Enabled")
                           : restartRequired()                        ? PresentationText::tr("Disabled · restart required")
                                                                      : PresentationText::tr("Not enabled");
  state.hormStatus = PresentationText::tr("Current: %1").arg(currentHorm);
  if (pending.hormEnabled)
    state.hormStatus +=
        u'\n' +
        PresentationText::tr("Draft: %1 · apply required").arg(*pending.hormEnabled ? PresentationText::tr("Enabled") : PresentationText::tr("Disabled"));
  const auto protectRestriction = m_editor->allVolumesProtectionRestriction(true);
  const auto unprotectRestriction = m_editor->allVolumesProtectionRestriction(false);
  state.protectReason = restrictionText(protectRestriction);
  state.unprotectReason = restrictionText(unprotectRestriction);
  state.protectEnabled = !state.busy && protectRestriction.empty() && pending.allVolumesProtected != true;
  state.unprotectEnabled = !state.busy && unprotectRestriction.empty() && pending.allVolumesProtected != false;
  state.manageProtectionEnabled = !state.busy && (protectRestriction.empty() || unprotectRestriction.empty());
  if (observed.bulkProtection.protectAll.satisfied == true)
    state.protectionStatus = PresentationText::tr("Next startup: all volumes protected");
  else if (observed.bulkProtection.unprotectAll.satisfied == true)
    state.protectionStatus = PresentationText::tr("Next startup: all volumes unprotected");
  else if (observed.bulkProtection.protectAll.satisfied == false && observed.bulkProtection.unprotectAll.satisfied == false)
    state.protectionStatus = PresentationText::tr("Next startup: individual volume settings");
  else
    state.protectionStatus = PresentationText::tr("State unknown");
  if (pending.allVolumesProtected)
    state.protectionStatus += u'\n' + PresentationText::tr("Draft: %1 · apply required")
                                          .arg(*pending.allVolumesProtected ? PresentationText::tr("Protect all") : PresentationText::tr("Unprotect all"));
  if (awaitingInitialSnapshot) state.protectionStatus = PresentationText::tr("Reading state…");
  state.readError = observed.readError;
  return state;
}
OverlayMaintenanceViewModel::DialogState OverlayMaintenanceViewModel::dialogState(const QString& reason, const bool failed, const bool awaitingData,
                                                                                  const bool success) const {
  DialogState state;
  state.busy = busy();
  state.activityVisible = awaitingData;
  state.cancelLabel = PresentationText::tr("Cancel");
  state.feedbackTone = failed ? DialogFeedbackTone::Error : success ? DialogFeedbackTone::Success : DialogFeedbackTone::Warning;
  state.feedbackHeading = failed ? PresentationText::tr("The result could not be confirmed") : QString{};
  state.feedback = failed ? PresentationText::tr("The current UWF state could not be read. Refresh before continuing.") : reason;
  if (draftEdited() && !m_editor->canCommitDraft() && !failed) state.feedback = issueText(m_editor->draftCommitRestriction());
  state.feedbackVisible = !awaitingData && !state.feedback.isEmpty();
  return state;
}
OverlayMaintenanceViewModel::DialogState OverlayMaintenanceViewModel::fullCommitDialogState() const {
  const bool failed = m_editor->observationFailed();
  const bool modeEnabled = snapshot().runtime.fullCommitActive();
  const bool unsupported = !snapshot().capabilities.fullCommit.canAttempt();
  const bool awaitingData = busy() && !modeEnabled && !unsupported && (!hasSnapshot() || !snapshot().runtime.fullCommit.has_value());
  const bool pendingRemoval = !modeEnabled && draft().fullCommit;
  const bool reread = !modeEnabled && !pendingRemoval && (failed || (!unsupported && (!hasSnapshot() || !snapshot().runtime.fullCommit.has_value())));
  auto state = pendingRemoval
                   ? dialogState(PresentationText::tr("Full volume commit is pending in the draft and has not started. Confirming removes it from the draft."),
                                 false, awaitingData)
                   : dialogState(issueText(m_editor->fullCommitRestriction()), failed, awaitingData);
  state.title = modeEnabled      ? fullCommitLabel()
                : pendingRemoval ? PresentationText::tr("Remove pending full volume commit from draft?")
                                 : PresentationText::tr("Add full volume commit to the draft?");
  if (modeEnabled) {
    state.feedbackTone = DialogFeedbackTone::Neutral;
    state.cancelLabel = PresentationText::tr("Close");
  } else if (pendingRemoval) {
    state.feedbackTone = DialogFeedbackTone::Neutral;
  }
  state.submitVisible = !modeEnabled;
  state.submitLabel = awaitingData     ? PresentationText::tr("Processing…")
                      : pendingRemoval ? PresentationText::tr("Remove from draft")
                      : reread         ? PresentationText::tr("Read state again")
                                       : PresentationText::tr("Add to draft");
  state.submitEnabled = !state.busy && !modeEnabled && !draftConflicted() && (pendingRemoval || reread || canFullCommit());
  return state;
}
QString OverlayMaintenanceViewModel::selectedStorageVolume(const std::optional<QString>& selectedVolume) const {
  if (selectedVolume) return *selectedVolume;
  const auto& observed = snapshot();
  auto preferred = draft().storageVolume.value_or(observed.storage.next.volumeId.value_or(observed.storage.systemVolumeId.value_or(QString{})));
  if (preferred.isEmpty() && !observed.storage.systemDrive.isEmpty() && observed.storage.volumes)
    for (const auto& volume : *observed.storage.volumes)
      if (volume.driveLetter.compare(observed.storage.systemDrive, Qt::CaseInsensitive) == 0) preferred = volume.id;
  return preferred;
}
OverlayMaintenanceViewModel::StorageDialogState OverlayMaintenanceViewModel::storageDialogState(const std::optional<QString>& selectedVolume) const {
  StorageDialogState state;
  const auto& observed = snapshot();
  const auto preferred = selectedStorageVolume(selectedVolume);
  std::vector<const app::OverlaySwapVolume*> ordered;
  if (observed.storage.volumes) {
    ordered.reserve(observed.storage.volumes->size());
    for (const auto& volume : *observed.storage.volumes) ordered.push_back(&volume);
  }
  const auto location = [](const auto& volume) { return volume.driveLetter.isEmpty() ? volume.id : volume.driveLetter; };
  std::ranges::sort(ordered,
                    [&location](const auto* first, const auto* second) { return QString::localeAwareCompare(location(*first), location(*second)) < 0; });
  QString selected;
  for (const auto* volume : ordered) {
    const auto address = location(*volume);
    auto name = volume->label.isEmpty() ? address : PresentationText::tr("%1 (%2)").arg(volume->label, address);
    constexpr double bytesPerGiB = 1073741824.0;
    if (volume->freeBytes) {
      const auto available = PresentationText::tr("%1 GB available").arg(QString::number(static_cast<double>(*volume->freeBytes) / bytesPerGiB, 'f', 0));
      name = PresentationText::tr("%1 · %2").arg(name, available);
    }
    if (app::sameVolumeId(volume->id, preferred) && volume->eligible) {
      state.selectedIndex = static_cast<int>(state.volumes.size());
      selected = address;
    }
    state.volumes.push_back({volume->id, name, volume->eligible});
  }
  const auto restriction = m_editor->storageRestriction();
  const auto reason = issueText(restriction);
  const bool failed = m_editor->observationFailed();
  const bool configured = !selectedVolume && !failed && swapRestartRequired();
  const bool reread = failed || !hasSnapshot() || !observed.storage.volumes;
  const bool awaitingData = busy() && (!hasObservedDetails() || !observed.storage.volumes);
  const auto success = PresentationText::tr("Configured; takes effect after restarting. The overlay from this startup will not be moved to the new location.");
  state.dialog = dialogState(configured ? success : reason, failed, awaitingData, configured);
  state.dialog.title = PresentationText::tr("Configure storage location");
  if (configured) {
    state.dialog.feedbackHeading = PresentationText::tr("Configured; takes effect after restarting");
    state.dialog.cancelLabel = PresentationText::tr("Close");
  }
  state.dialog.submitLabel = awaitingData                          ? PresentationText::tr("Processing…")
                             : reread                              ? PresentationText::tr("Read state again")
                             : configured || draft().storageVolume ? PresentationText::tr("Save draft")
                                                                   : PresentationText::tr("Add to draft");
  state.dialog.submitEnabled =
      !state.dialog.busy && !draftConflicted() && (reread ? observed.capabilities.swap.canAttempt() : restriction.empty() && state.selectedIndex >= 0);
  state.selectionEnabled = !state.dialog.busy && !failed && restriction.empty();
  const auto filter = observed.policy.current.filterEnabled.observedValue();
  state.filter = !filter ? PresentationText::tr("Unknown") : *filter ? PresentationText::tr("Enabled") : PresentationText::tr("Disabled");
  state.currentType = currentOverlayTypeText();
  state.selectedVolume = selected.isEmpty() ? PresentationText::tr("Not selected") : selected;
  state.nextType = storageTargetTypeText();
  auto capacity = observed.storage.maximumOverlaySize;
  if (const auto policy = m_policy.lock()) {
    auto maintenance = draft();
    if (!preferred.isEmpty()) maintenance.storageVolume = preferred;
    capacity = policy->targetOverlay(policy->projectEdit(policy->beginEdit(), maintenance)).maximumSizeMb;
  }
  state.capacity = capacity ? PresentationText::tr("%1 MB").arg(*capacity) : PresentationText::tr("Unknown");
  const auto previous = storageLocationText(observed.storage.next);
  state.previousHost = observed.storage.next.volumeId && !selected.isEmpty()
                           ? (app::sameVolumeId(*observed.storage.next.volumeId, preferred) ? PresentationText::tr("%1 (already configured)").arg(previous)
                                                                                            : PresentationText::tr("%1 (will be replaced)").arg(previous))
                           : previous;
  state.previousHostHint = storageLocationError(observed.storage.next);
  state.removeDraftVisible = draft().storageVolume.has_value();
  state.removeDraftEnabled = state.removeDraftVisible && !state.dialog.busy && !draftConflicted();
  return state;
}
OverlayMaintenanceViewModel::HormDialogState OverlayMaintenanceViewModel::hormDialogState() const {
  HormDialogState state;
  const auto& observed = snapshot();
  const bool failed = hasSnapshot() && !observed.runtime.hormEnabled.has_value();
  const bool unknown = !hasSnapshot() || !observed.runtime.hormEnabled.has_value();
  state.pendingRemoval = draft().hormEnabled.has_value();
  if (state.pendingRemoval) {
    const bool pendingEnable = *draft().hormEnabled;
    const bool awaitingData = busy() && !hasSnapshot();
    state.dialog = dialogState({}, false, awaitingData);
    state.dialog.title =
        pendingEnable ? PresentationText::tr("Remove pending HORM enable from draft?") : PresentationText::tr("Remove pending HORM disable from draft?");
    state.effectText =
        pendingEnable
            ? PresentationText::tr("HORM is not enabled yet. Confirming removes the pending enable change from the draft without changing the system.")
            : PresentationText::tr(
                  "HORM is still active in the current session. Confirming removes the pending disable change from the draft without changing the system.");
    state.dialog.submitLabel = awaitingData ? PresentationText::tr("Processing…") : PresentationText::tr("Remove from draft");
    state.dialog.submitEnabled = !state.dialog.busy && !draftConflicted();
    return state;
  }
  state.disabling = hormActive();
  const bool target = !state.disabling;
  const auto evaluated = m_editor->evaluateHorm(target);
  const auto& restriction = evaluated.restriction;
  const auto& eligibility = evaluated.eligibility;
  const auto reason = issueText(restriction);
  const bool awaitingData = busy() && (state.disabling ? (!hasSnapshot() || !observed.runtime.hormEnabled.has_value()) : !hasObservedDetails());
  // The checklist describes observations; the primary restriction also gives
  // the next action (for example enabling UWF and restarting). Keep it visible.
  state.dialog = dialogState(reason, failed, awaitingData);
  state.dialog.title = state.disabling ? PresentationText::tr("Disable saved-state startup?") : PresentationText::tr("Enable saved-state startup?");
  state.effectText = PresentationText::tr(
      "Disabling HORM does not turn off UWF or Read-Only Media mode and does not save changes on protected disks. Restart before checking the available "
      "actions.");
  for (std::size_t index = 0; index < state.requirements.size(); ++index) {
    auto& requirement = state.requirements[index];
    requirement.met = awaitingData ? std::nullopt : eligibility.requirements[index];
    requirement.text = awaitingData       ? PresentationText::tr("Reading state…")
                       : !requirement.met ? PresentationText::tr("Unable to read")
                       : *requirement.met ? PresentationText::tr("Met")
                                          : PresentationText::tr("Not met");
  }
  state.requirements[2].hint = observed.horm.hibernationError;
  if (!awaitingData && observed.horm.hibernationAvailable == false) state.requirements[2].text = hibernationStateText();
  state.requirements[3].hint = observed.horm.allVolumesProtectedError;
  state.blockedVolumes = hormBlockedVolumes();
  state.blockersVisible = !awaitingData && !state.blockedVolumes.empty();
  const bool pendingProtection = draft().allVolumesProtected == true;
  const bool nextProtected = observed.bulkProtection.protectAll.satisfied == true && observed.horm.allVolumesProtected != true;
  const bool needsProtection = observed.horm.allVolumesProtected == false ||
                               (observed.policy.current.filterEnabled.observedValue() == false && observed.bulkProtection.protectAll.satisfied == false);
  state.protectionVisible = target && !awaitingData && needsProtection;
  state.protectionPendingVisible = state.protectionVisible && (pendingProtection || nextProtected);
  state.protectionText = pendingProtection ? PresentationText::tr("Protection for all volumes is pending apply")
                                           : PresentationText::tr("Volume protection takes effect after restarting");
  const auto protectionRestriction = m_editor->allVolumesProtectionRestriction(true);
  state.protectionHint = restrictionText(protectionRestriction);
  state.protectEnabled = !state.dialog.busy && state.protectionVisible && !pendingProtection && !nextProtected && protectionRestriction.empty();
  const bool protectionOnlyDraft = state.protectionVisible && pendingProtection;
  state.dialog.submitLabel = awaitingData          ? PresentationText::tr("Processing…")
                             : protectionOnlyDraft ? PresentationText::tr("OK")
                                                   : PresentationText::tr("Add to draft");
  state.dialog.submitHint = restrictionText(restriction);
  state.dialog.submitEnabled =
      !state.dialog.busy && !draftConflicted() && ((protectionOnlyDraft && canCommitDraft()) || (!unknown && !failed && restriction.empty()));
  return state;
}
bool OverlayMaintenanceViewModel::submitFullCommitDraft() {
  if (!fullCommitDialogState().submitEnabled) return false;
  const auto editor = m_editor;
  if (!snapshot().runtime.fullCommitActive() && draft().fullCommit) return editor->unstageFullCommit() && editor->commitDraft();
  if (m_editor->observationFailed() || !hasSnapshot() || !snapshot().runtime.fullCommit.has_value()) {
    refresh();
    return false;
  }
  return editor->stageFullCommit() && editor->commitDraft();
}
bool OverlayMaintenanceViewModel::submitStorageDraft(const std::optional<QString>& selectedVolume) {
  const auto state = storageDialogState(selectedVolume);
  if (!state.dialog.submitEnabled) return false;
  if (m_editor->observationFailed() || !hasSnapshot() || !snapshot().storage.volumes) {
    refresh();
    return false;
  }
  const auto editor = m_editor;
  return editor->stageStorageLocation(state.volumes.at(static_cast<std::size_t>(state.selectedIndex)).id) && editor->commitDraft();
}
bool OverlayMaintenanceViewModel::removeStorageDraft() {
  if (!storageDialogState().removeDraftEnabled) return false;
  const auto editor = m_editor;
  return editor->unstageStorageLocation() && editor->commitDraft();
}
bool OverlayMaintenanceViewModel::submitHormDraft() {
  const auto state = hormDialogState();
  if (!state.dialog.submitEnabled) return false;
  const auto editor = m_editor;
  if (state.pendingRemoval) return editor->unstageHorm() && editor->commitDraft();
  if (state.protectionVisible && draft().allVolumesProtected == true) return editor->commitDraft();
  return editor->stageHorm(!state.disabling) && editor->commitDraft();
}
void OverlayMaintenanceViewModel::adoptPublishedState() {
  if (m_source) {
    m_source->adoptPublishedState();
    return;
  }
  auto observed = m_actions->snapshot();
  if (!observed) return;
  const QPointer self(this);
  const auto editor = m_editor;
  const bool idle = !busy();
  const auto revision = m_readRevision;
  editor->applySnapshot(std::move(*observed));
  if (self && idle && revision == m_readRevision) emit refreshFinished(!editor->observationFailed());
}
void OverlayMaintenanceViewModel::refresh() {
  if (m_source) {
    m_source->refresh();
    return;
  }
  if (busy()) return;
  const auto editor = m_editor;
  const auto actions = m_actions;
  const QPointer self(this);
  const auto revision = ++m_readRevision;
  m_task.start([actions](const std::stop_token stop) { return actions->observe(stop); },
               [self, editor, actions, revision](AsyncResult<app::OverlayMaintenanceSnapshot> response) {
                 app::OverlayMaintenanceSnapshot observed;
                 if (const auto failure = std::get_if<std::exception_ptr>(&response))
                   observed.readError = PresentationText::exceptionMessage(*failure);
                 else
                   observed = std::get<app::OverlayMaintenanceSnapshot>(std::move(response));
                 // The worker's host details may finish after an ordinary
                 // configuration write. The current published projection owns
                 // configuration values; the returned payload cannot roll them
                 // back in the maintenance editor.
                 try {
                   if (auto published = actions->snapshot()) {
                     if (!observed.readError.isEmpty() && !published->readError.contains(observed.readError)) {
                       if (!published->readError.isEmpty()) published->readError += u'\n';
                       published->readError += observed.readError;
                     }
                     observed = std::move(*published);
                   }
                 } catch (const std::exception& error) {
                   if (!observed.readError.isEmpty()) observed.readError += u'\n';
                   observed.readError += QString::fromUtf8(error.what());
                 }
                 editor->applySnapshot(std::move(observed), [&] {
                   if (self && self->m_readRevision == revision) self->m_detailsObserved = !editor->observationFailed();
                   if (self) emit self->observationReady();
                   if (self && self->m_readRevision == revision) emit self->busyChanged();
                 });
                 if (self && self->m_readRevision == revision) emit self->refreshFinished(!editor->observationFailed());
               });
  emit busyChanged();
  if (self && revision == m_readRevision) emit stateChanged();
}
}  // namespace uwf::presentation
#include "moc_OverlayMaintenanceViewModel.cpp"
