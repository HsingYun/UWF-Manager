// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/editing/OverlayMaintenanceEditor.h"

#include <QPointer>
#include <algorithm>
#include <stdexcept>
#include <utility>

#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/configuration/editing/DraftMerge.h"
#include "application/overlay/HormEligibility.h"
#include "domain/uwf/model/UwfModel.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"

namespace uwf::app {
namespace {
using MaintenanceMerge = ThreeWayDraft<OverlayMaintenanceChanges, &OverlayMaintenanceChanges::storageVolume, &OverlayMaintenanceChanges::hormEnabled,
                                       &OverlayMaintenanceChanges::allVolumesProtected, &OverlayMaintenanceChanges::fullCommit>;

OverlayMaintenanceEditor::Restriction planRestriction(const OverlayMaintenanceSnapshot& observed, OverlayMaintenanceChanges changes) {
  ConfigurationPlan plan;
  plan.maintenance = std::move(changes);
  try {
    validateOverlayMaintenancePlan(plan, {&observed, observed.policy.current, observed.policy.currentCommitState(observed.runtime)});
  } catch (const MaintenanceValidationError& error) {
    return error.issue();
  }
  return {};
}
}  // namespace
OverlayMaintenanceEditor::Update OverlayMaintenanceEditor::beginUpdate() {
  static constexpr Update::Signal snapshot[] = {&OverlayMaintenanceEditor::pendingChanged, &OverlayMaintenanceEditor::stateChanged};
  return Update::begin<snapshot>(*this);
}

OverlayMaintenanceEditor::OverlayMaintenanceEditor(std::shared_ptr<OverlayMaintenanceEditor> source)
    : m_observation(source->m_observation), m_source(std::move(source)), m_origin(m_source->draft()), m_draft(m_origin) {
  connect(m_source.get(), &OverlayMaintenanceEditor::pendingChanged, this, &OverlayMaintenanceEditor::rebaseDraft);
  connect(m_source.get(), &OverlayMaintenanceEditor::stateChanged, this, &OverlayMaintenanceEditor::stateChanged);
}
std::shared_ptr<OverlayMaintenanceEditor> OverlayMaintenanceEditor::editDraft(std::shared_ptr<OverlayMaintenanceEditor> source) {
  if (!source) throw std::invalid_argument("A maintenance draft edit requires a source");
  return std::shared_ptr<OverlayMaintenanceEditor>(new OverlayMaintenanceEditor(std::move(source)));
}
void OverlayMaintenanceEditor::finishBatch() {
  if (m_batch.finish()) notifyDraftChanged();
}
void OverlayMaintenanceEditor::notifyDraftChanged() {
  if (m_batch.defer()) return;
  const QPointer self(this);
  emit pendingChanged();
  if (self) emit stateChanged();
}
bool OverlayMaintenanceEditor::draftEdited() const { return m_source && m_draft != m_origin; }

bool OverlayMaintenanceEditor::draftConflicted() const { return m_source && MaintenanceMerge::merge(m_origin, m_draft, m_source->draft()).conflicted; }

bool OverlayMaintenanceEditor::canCommitDraft() const {
  if (!m_source) return false;
  return draftCommitRestriction().empty();
}

OverlayMaintenanceEditor::Restriction OverlayMaintenanceEditor::draftCommitRestriction() const {
  if (!draftEdited()) return {};
  if (draftConflicted()) return EditIssue::DraftChanged;
  if (const auto reason = commonRestriction(); !reason.empty()) return reason;
  if (m_draft.storageVolume != m_origin.storageVolume && m_draft.storageVolume) {
    if (const auto reason = storageRestriction(); !reason.empty()) return reason;
    if (!storageVolumeEligible(*m_draft.storageVolume)) return MaintenancePlanIssue::StorageVolumeUnavailable;
  }
  if (m_draft.hormEnabled != m_origin.hormEnabled && m_draft.hormEnabled)
    if (const auto reason = hormRestriction(*m_draft.hormEnabled); !reason.empty()) return reason;
  if (m_draft.allVolumesProtected != m_origin.allVolumesProtected && m_draft.allVolumesProtected)
    if (const auto reason = allVolumesProtectionRestriction(*m_draft.allVolumesProtected); !reason.empty()) return reason;
  if (m_draft.fullCommit != m_origin.fullCommit && m_draft.fullCommit) return fullCommitRestriction();
  return {};
}

bool OverlayMaintenanceEditor::commitDraft() {
  if (!canCommitDraft()) return false;
  auto merged = MaintenanceMerge::merge(m_origin, m_draft, m_source->draft()).draft;
  m_origin = merged;
  m_draft = merged;
  const auto source = m_source;
  source->replaceDraft(merged);
  return true;
}

void OverlayMaintenanceEditor::rebaseDraft() {
  const auto before = m_draft;
  MaintenanceMerge::rebase(m_origin, m_draft, m_source->draft(), [](auto) {});
  publishDraft(before);
}

bool OverlayMaintenanceEditor::currentRomLoaded() const {
  const auto& current = snapshot().policy.current;
  const auto flags = current.flags.observedValue();
  return current.filterEnabled.observedValue() == true && flags && flags->readOnlyMedia();
}

bool OverlayMaintenanceEditor::swapRestartRequired() const {
  if (m_observation->swapConfigured) return true;
  const auto& observed = snapshot();
  if (core::overlayTypeFromValue(observed.policy.next.overlayType.observedValue()) != core::OverlayType::Disk) return false;
  if (observed.storage.volumes && std::ranges::any_of(*observed.storage.volumes, [](const auto& volume) {
        return (volume.nextMarker && *volume.nextMarker != 0) && volume.currentMarker && *volume.currentMarker == 0;
      }))
    return true;
  if (observed.storage.next.origin == OverlayStorageOrigin::ConfiguredMarker && observed.storage.next.issue == OverlayStorageIssue::None &&
      observed.storage.next.volumeId && observed.storage.current.origin != OverlayStorageOrigin::Unknown &&
      observed.storage.current.issue == OverlayStorageIssue::None) {
    if (observed.storage.current.origin == OverlayStorageOrigin::NotUsed) return true;
    if (observed.storage.current.volumeId && !sameVolumeId(*observed.storage.current.volumeId, *observed.storage.next.volumeId)) return true;
  }
  return false;
}

OverlayMaintenanceEditor::Restriction OverlayMaintenanceEditor::commonRestriction() const {
  if (!m_observation->elevated) return EditIssue::AdministratorRequired;
  if (!hasSnapshot()) return EditIssue::SnapshotRequired;
  if (m_observation->writesBlocked) return EditIssue::WritesBlocked;
  return {};
}

OverlayMaintenanceEditor::Restriction OverlayMaintenanceEditor::fullCommitRestriction() const {
  const auto& observed = snapshot();
  if (observed.runtime.fullCommitActive()) return EditIssue::FullCommitStarted;
  if (const auto reason = commonRestriction(); !reason.empty()) return reason;
  if (!observed.capabilities.fullCommit.canAttempt() || observed.policy.current.flags.isUnsupported()) return MaintenancePlanIssue::FullCommitUnsupported;
  if (!observed.policy.current.filterEnabled.observedValue() || !observed.policy.current.flags.observedValue()) return EditIssue::ProtectionUnknown;
  if (!currentRomLoaded()) return MaintenancePlanIssue::FullCommitRequiresReadOnlyMedia;
  if (m_observation->restartRequired || hormActive()) return MaintenancePlanIssue::FullCommitRequiresHormDisabled;
  // Require both OverlayCommit and control-device romDisposition observations before staging a new Full Commit.
  if (!observed.runtime.hormEnabled || !observed.runtime.fullCommit || !observed.runtime.romDisposition) return EditIssue::CommitStateUnknown;
  return planRestriction(observed, {.fullCommit = true});
}

OverlayMaintenanceEditor::Restriction OverlayMaintenanceEditor::storageRestriction() const {
  if (const auto reason = commonRestriction(); !reason.empty()) return reason;
  const auto& observed = snapshot();
  if (!observed.capabilities.swap.canAttempt()) return MaintenancePlanIssue::StorageUnsupported;
  const auto filter = observed.policy.current.filterEnabled.observedValue();
  if (!filter) return MaintenancePlanIssue::StorageStateUnavailable;
  if (*filter) return MaintenancePlanIssue::StorageRequiresFilterDisabled;
  if (m_observation->restartRequired || hormActive()) return MaintenancePlanIssue::StorageRequiresHormDisabled;
  if (!observed.runtime.hormEnabled) return MaintenancePlanIssue::HormStateUnavailable;
  // Capacity may be edited in the same ordinary configuration draft. The
  // combined review validates the final Disk capacity before any execution.
  if (!observed.storage.volumes || std::ranges::none_of(*observed.storage.volumes, [](const auto& volume) { return volume.eligible; }))
    return EditIssue::NoEligibleStorageVolume;
  return {};
}

OverlayMaintenanceEditor::HormEvaluation OverlayMaintenanceEditor::evaluateHorm(const bool enabled) const {
  auto eligibility = hormEligibility(enabled);
  // Returning to the observed state only removes an in-memory intent.
  if (m_draft.hormEnabled && snapshot().runtime.hormEnabled == enabled) return {std::move(eligibility), {}};
  if (const auto reason = commonRestriction(); !reason.empty()) return {std::move(eligibility), reason};
  if (enabled && m_observation->restartRequired) return {std::move(eligibility), EditIssue::HormRequiresRestart};
  const auto issue = eligibility.allowed() ? Restriction{} : Restriction{eligibility.issue};
  return {std::move(eligibility), issue};
}

OverlayMaintenanceEditor::Restriction OverlayMaintenanceEditor::hormRestriction(const bool enabled) const { return evaluateHorm(enabled).restriction; }

OverlayMaintenanceEditor::Restriction OverlayMaintenanceEditor::allVolumesProtectionRestriction(const bool enabled) const {
  if (const auto reason = commonRestriction(); !reason.empty()) return reason;
  const auto& state = snapshot();
  const auto& capability = enabled ? state.capabilities.protectAll : state.capabilities.unprotectAll;
  if (!capability.canAttempt()) return MaintenancePlanIssue::BatchProtectionUnsupported;
  if (!state.runtime.hormEnabled) return MaintenancePlanIssue::HormStateUnavailable;
  if (hormActive()) return EditIssue::BulkProtectionRequiresRestart;
  const core::ConfigurationModeState mode{state.policy.current.filterEnabled.observedValue(), state.systemVolumeProtected,
                                          state.policy.currentCommitState(state.runtimeState())};
  const auto persistence = core::configurationWriteRestriction(mode);
  if (persistence == core::ConfigurationWriteRestriction::RomVolatile) return EditIssue::ConfigurationNotPersistent;
  if (persistence == core::ConfigurationWriteRestriction::RomUnverifiable) return EditIssue::ConfigurationPersistenceUnverifiable;
  if (persistence == core::ConfigurationWriteRestriction::Unknown) return EditIssue::ProtectionUnknown;
  return {};
}

HormEligibility OverlayMaintenanceEditor::hormEligibility(const bool enabled) const { return evaluateHormEligibility(snapshot(), enabled); }

void OverlayMaintenanceEditor::setInteractionContext(const bool elevated, const bool writesBlocked) {
  if (m_source) {
    m_source->setInteractionContext(elevated, writesBlocked);
    return;
  }
  if (m_observation->elevated == elevated && m_observation->writesBlocked == writesBlocked) return;
  m_observation->elevated = elevated;
  m_observation->writesBlocked = writesBlocked;
  emit stateChanged();
}

void OverlayMaintenanceEditor::publishDraft(const OverlayMaintenanceChanges& before, const bool observedScope) {
  const QPointer self(this);
  const bool bulkChanged = m_draft.allVolumesProtected != before.allVolumesProtected;
  if (bulkChanged || (observedScope && m_draft.allVolumesProtected)) emit bulkProtectionChanged(bulkChanged);
  if (!self) return;
  if (m_draft != before)
    notifyDraftChanged();
  else if (observedScope)
    emit stateChanged();
}

bool OverlayMaintenanceEditor::stageFullCommit() {
  if (snapshot().runtime.fullCommitActive()) return false;
  if (m_draft.fullCommit) return true;
  if (!canFullCommit()) return false;
  const auto before = m_draft;
  m_draft.fullCommit = true;
  publishDraft(before);
  return true;
}

bool OverlayMaintenanceEditor::unstageFullCommit() {
  const auto before = m_draft;
  m_draft.fullCommit = false;
  publishDraft(before);
  return before.fullCommit;
}

bool OverlayMaintenanceEditor::stageStorageLocation(const QString& volume) {
  if (!canCreateSwap() || !storageVolumeEligible(volume)) return false;
  const auto before = m_draft;
  m_draft.storageVolume = volume;
  publishDraft(before);
  return true;
}

bool OverlayMaintenanceEditor::unstageStorageLocation() {
  const auto before = m_draft;
  m_draft.storageVolume.reset();
  publishDraft(before);
  return before.storageVolume.has_value();
}

bool OverlayMaintenanceEditor::storageVolumeEligible(const QString& volume) const {
  return snapshot().storage.volumes &&
         std::ranges::any_of(*snapshot().storage.volumes, [&](const auto& item) { return sameVolumeId(item.id, volume) && item.eligible; });
}

bool OverlayMaintenanceEditor::stageHorm(const bool enabled) {
  if (!canSetHorm(enabled)) return false;
  const auto before = m_draft;
  m_draft.hormEnabled = snapshot().runtime.hormEnabled == enabled ? std::nullopt : std::optional<bool>{enabled};
  publishDraft(before);
  return true;
}

bool OverlayMaintenanceEditor::unstageHorm() {
  const auto before = m_draft;
  m_draft.hormEnabled.reset();
  publishDraft(before);
  return before.hormEnabled.has_value();
}

bool OverlayMaintenanceEditor::stageAllVolumesProtection(const bool enabled) {
  if (!allVolumesProtectionRestriction(enabled).empty()) return false;
  const auto before = m_draft;
  m_draft.allVolumesProtected = enabled;
  const QPointer self(this);
  if (before.allVolumesProtected == enabled) emit bulkProtectionChanged(true);
  if (self) publishDraft(before);
  return true;
}

void OverlayMaintenanceEditor::discardDraft() {
  if (m_source) m_origin = m_source->draft();
  replaceDraft({});
}

void OverlayMaintenanceEditor::replaceDraft(const OverlayMaintenanceChanges& draft) {
  const auto before = m_draft;
  if (before == draft) return;
  m_draft = draft;
  if (snapshot().runtime.fullCommitActive()) m_draft.fullCommit = false;
  publishDraft(before);
}

void OverlayMaintenanceEditor::adoptObservation(OverlayMaintenanceSnapshot observed, const bool reconcileFullCommit) {
  const auto oldHorm = snapshot().runtime.hormEnabled;
  if (oldHorm == true && observed.runtime.hormEnabled == false) m_observation->restartRequired = true;
  if (observed.runtime.fullCommitActive()) m_observation->fullCommitObserved = true;
  if (m_observation->fullCommitObserved) observed.runtime.fullCommit = true;
  m_observation->snapshot = std::move(observed);
  // Full Commit's observed trigger must prevent any repeat. Storage markers
  // and the HORM flag are scalar observations, not complete workflow receipts:
  // they may match after a failed or only partially completed operation.
  if (reconcileFullCommit && m_draft.fullCommit && snapshot().runtime.fullCommitActive()) m_draft.fullCommit = false;
}

void OverlayMaintenanceEditor::reconcileAppliedDraft(const OverlayMaintenanceChanges& confirmed, const OverlayMaintenanceSnapshot& observed) {
  if (m_source) {
    m_source->reconcileAppliedDraft(confirmed, observed);
    return;
  }
  const auto before = m_draft;
  adoptObservation(observed, false);
  if (confirmed.storageVolume && storageTargetSatisfied(observed, *confirmed.storageVolume)) {
    m_observation->swapConfigured = true;
    if (m_draft.storageVolume && sameVolumeId(*m_draft.storageVolume, *confirmed.storageVolume)) m_draft.storageVolume.reset();
  }
  if (confirmed.hormEnabled && observed.runtime.hormEnabled == confirmed.hormEnabled) {
    if (!*confirmed.hormEnabled) m_observation->restartRequired = true;
    if (m_draft.hormEnabled == confirmed.hormEnabled) m_draft.hormEnabled.reset();
  }
  if (confirmed.fullCommit && observed.runtime.fullCommitActive() && m_draft.fullCommit) m_draft.fullCommit = false;
  // Confirmation names a successful workflow receipt. Later single-volume
  // overrides can legitimately make the final aggregate differ from the bulk.
  if (confirmed.allVolumesProtected && m_draft.allVolumesProtected == confirmed.allVolumesProtected) m_draft.allVolumesProtected.reset();
  const QPointer self(this);
  emit receiptApplied();
  if (!self) return;
  publishDraft(before, true);
}
void OverlayMaintenanceEditor::applySnapshot(OverlayMaintenanceSnapshot observed, const std::function<void()>& afterInstall) {
  if (m_source) {
    m_source->applySnapshot(std::move(observed), afterInstall);
    return;
  }
  const auto before = m_draft;
  const QPointer self(this);
  adoptObservation(std::move(observed), true);
  if (afterInstall) afterInstall();
  if (!self) return;
  publishDraft(before, true);
}
}  // namespace uwf::app
#include "moc_OverlayMaintenanceEditor.cpp"
