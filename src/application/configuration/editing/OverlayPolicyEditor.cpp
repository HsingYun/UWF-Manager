// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/editing/OverlayPolicyEditor.h"

#include <QPointer>
#include <stdexcept>
#include <utility>

#include "application/configuration/editing/OverlayMaintenanceEditor.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"

namespace uwf::app {
namespace {
std::optional<bool> flag(const PolicyObservation<OverlayFlags>& observation, const OverlayPolicyField field) {
  const auto* flags = observation.valuePtr();
  if (!flags) return std::nullopt;
  switch (field) {
    case OverlayPolicyField::Passthrough:
      return flags->passthrough();
    case OverlayPolicyField::Persistent:
      return flags->persistent();
    case OverlayPolicyField::ReadOnlyMedia:
      return flags->readOnlyMedia();
    default:
      return std::nullopt;
  }
}
}  // namespace

OverlayPolicyEditor::Update OverlayPolicyEditor::beginUpdate() {
  static constexpr Update::Signal snapshot[] = {&OverlayPolicyEditor::stateChanged, &OverlayPolicyEditor::pendingChanged};
  return Update::begin<snapshot, &OverlayPolicyEditor::stateChanged>(*this);
}

OverlayPolicyEditor::Snapshot OverlayPolicyEditor::captureSnapshot() const {
  return {m_baseline, m_intent, m_snapshot, m_overlayChanges, m_generation, m_controlsEnabled};
}

void OverlayPolicyEditor::restoreSnapshot(Snapshot snapshot) {
  m_baseline = std::move(snapshot.baseline);
  m_intent = std::move(snapshot.intent);
  m_snapshot = snapshot.snapshot ? std::move(snapshot.snapshot) : std::make_shared<const core::UwfSnapshot>();
  m_overlayChanges = std::move(snapshot.overlayChanges);
  m_generation = snapshot.generation;
  m_controlsEnabled = snapshot.controlsEnabled;
}

void OverlayPolicyEditor::editIntent(const OverlayPolicyDelta& changes) {
  if (changes.reset == PersistentReset::UseSavedMode) throw std::invalid_argument("Reset selector 255 is read-only in application configuration");
  const auto merge = [](auto& pending, const auto& requested) {
    if (requested) pending = requested;
  };
  merge(m_intent.passthrough, changes.passthrough);
  merge(m_intent.persistent, changes.persistent);
  merge(m_intent.readOnlyMedia, changes.readOnlyMedia);
  merge(m_intent.reset, changes.reset);
}

void OverlayPolicyEditor::setIntent(OverlayPolicyDelta intent) {
  if (intent.reset == PersistentReset::UseSavedMode) throw std::invalid_argument("Reset selector 255 is read-only in application configuration");
  m_intent = std::move(intent);
}

void OverlayPolicyEditor::reset(OverlayPolicySnapshot policy, const core::UwfSnapshot& snapshot) {
  ++m_generation;
  m_intent = {};
  m_overlayChanges = {};
  rebaseBaseline(std::move(policy), snapshot);
}
void OverlayPolicyEditor::rebaseBaseline(OverlayPolicySnapshot policy, const core::UwfSnapshot& snapshot) {
  m_baseline = std::move(policy);
  // Policy projection reads only scalar session and runtime facts; drop volume
  // and exclusion inventories so per-render plan projections avoid heap copies.
  auto compact = std::make_shared<core::UwfSnapshot>();
  compact->uwfAvailable = snapshot.uwfAvailable;
  compact->elevated = snapshot.elevated;
  compact->current.filter = snapshot.current.filter;
  compact->current.overlay = snapshot.current.overlay;
  compact->next.filter = snapshot.next.filter;
  compact->next.overlay = snapshot.next.overlay;
  compact->runtime = snapshot.runtime;
  m_snapshot = std::move(compact);
  notifyDraftChanged();
}
void OverlayPolicyEditor::restoreChanges(const OverlayPolicyDelta& changes) {
  setIntent(overlayPolicyChanges(structuralBaseline(beginEdit()), changes));
  notifyDraftChanged();
}
void OverlayPolicyEditor::setOverlayChanges(core::OverlayConfigDelta changes) {
  if (m_overlayChanges == changes) return;
  m_overlayChanges = std::move(changes);
  emit stateChanged();
}
void OverlayPolicyEditor::setMaintenanceEditor(std::shared_ptr<OverlayMaintenanceEditor> maintenance) {
  if (m_maintenance == maintenance) return;
  if (m_maintenance) throw std::invalid_argument("Overlay policy already belongs to a maintenance edit context");
  m_maintenance = std::move(maintenance);
  if (m_maintenance) connect(m_maintenance.get(), &OverlayMaintenanceEditor::stateChanged, this, &OverlayPolicyEditor::stateChanged);
  emit stateChanged();
}
void OverlayPolicyEditor::setControlsEnabled(const bool enabled) {
  if (m_controlsEnabled == enabled) return;
  m_controlsEnabled = enabled;
  emit stateChanged();
}
void OverlayPolicyEditor::notifyDraftChanged() {
  if (m_batch.defer()) return;
  const QPointer guard(this);
  emit stateChanged();
  if (guard) emit pendingChanged();
}
void OverlayPolicyEditor::finishBatch() {
  if (m_batch.finish()) notifyDraftChanged();
}

std::optional<bool> OverlayPolicyEditor::value(const OverlayPolicyDelta& values, const OverlayPolicyField field) {
  switch (field) {
    case OverlayPolicyField::Passthrough:
      return values.passthrough;
    case OverlayPolicyField::Persistent:
      return values.persistent;
    case OverlayPolicyField::ReadOnlyMedia:
      return values.readOnlyMedia;
    case OverlayPolicyField::Reset:
      if (values.reset == PersistentReset::Clear) return true;
      if (values.reset == PersistentReset::Preserve) return false;
      return std::nullopt;
  }
  return std::nullopt;
}
void OverlayPolicyEditor::setValue(OverlayPolicyDelta& values, const OverlayPolicyField field, const std::optional<bool> enabled) {
  switch (field) {
    case OverlayPolicyField::Passthrough:
      values.passthrough = enabled;
      break;
    case OverlayPolicyField::Persistent:
      values.persistent = enabled;
      break;
    case OverlayPolicyField::ReadOnlyMedia:
      values.readOnlyMedia = enabled;
      break;
    case OverlayPolicyField::Reset:
      values.reset = enabled ? std::optional{*enabled ? PersistentReset::Clear : PersistentReset::Preserve} : std::nullopt;
      break;
  }
}
void OverlayPolicyEditor::setValue(OverlayPolicyEdit& edit, const OverlayPolicyField field, const bool enabled) {
  setValue(edit.intent, field, enabled);
  setValue(edit.values, field, enabled);
}
ConfigurationPlan OverlayPolicyEditor::plan(const OverlayPolicyEdit& edit, const bool includeIntent) const {
  ConfigurationPlan result;
  result.snapshot = *m_snapshot;
  result.setOverlayObservations(baseline(), m_maintenance && m_maintenance->hasSnapshot() ? std::optional{m_maintenance->snapshot()} : std::nullopt);
  result.changes.setOverlay = m_overlayChanges;
  result.maintenance = edit.maintenance;
  if (includeIntent) result.overlayPolicy = pendingChanges(edit);
  return result;
}
OverlayPolicySnapshot OverlayPolicyEditor::structuralBaseline(const OverlayPolicyEdit& edit) const {
  const auto context = plan(edit, false);
  auto projected = context.policySnapshot;
  const auto target = configurationOverlayTarget(context);
  projected.next.overlayType = PolicyObservation<std::int64_t>::available(static_cast<std::int64_t>(target.overlay.type));
  if (target.flags) projected.next.flags = PolicyObservation<OverlayFlags>::available(*target.flags);
  return projected;
}
OverlayPolicyDelta OverlayPolicyEditor::pendingChanges(const OverlayPolicyEdit& edit) const {
  return overlayPolicyChanges(structuralBaseline(edit), edit.intent);
}
OverlayPolicyDelta OverlayPolicyEditor::pendingChanges() const { return pendingChanges(beginEdit()); }
core::OverlayType OverlayPolicyEditor::targetType(const OverlayPolicyEdit& edit) const { return targetOverlay(edit).type; }
core::OverlayConfig OverlayPolicyEditor::targetOverlay(const OverlayPolicyEdit& edit) const { return configurationOverlayTarget(plan(edit)).overlay; }
OverlayPolicyEdit OverlayPolicyEditor::projectEdit(OverlayPolicyEdit edit, const OverlayMaintenanceChanges& maintenance) const {
  edit.maintenance = maintenance;
  edit.values = overlayPolicyValues(structuralBaseline(edit), edit.intent);
  return edit;
}
OverlayPolicyEdit OverlayPolicyEditor::beginEdit(const bool baselineOnly) const {
  OverlayPolicyEdit edit;
  edit.generation = m_generation;
  if (!baselineOnly) edit.intent = m_intent;
  return projectEdit(std::move(edit), m_maintenance ? m_maintenance->draft() : OverlayMaintenanceChanges{});
}
std::optional<bool> OverlayPolicyEditor::current(const OverlayPolicyField field) const {
  if (field == OverlayPolicyField::Reset) {
    // A reset request affects the next startup, not current overlay contents.
    return baseline().resetPersistentState.isAvailable() && baseline().resetMode() && baseline().resetMode() != PersistentReset::UseSavedMode
               ? std::optional{false}
               : std::nullopt;
  }
  return flag(baseline().current.flags, field);
}
bool OverlayPolicyEditor::currentRomSuppressed() const {
  if (baseline().current.filterEnabled.observedValue() != true || flag(baseline().current.flags, OverlayPolicyField::ReadOnlyMedia) != true) return false;
  return core::effectiveReadOnlyMedia(baseline().currentCommitState(core::configurationModeState(*m_snapshot).runtime)) == false;
}
int OverlayPolicyEditor::pendingCount(const OverlayPolicyEdit& edit) const {
  const auto changes = pendingChanges(edit);
  int count = 0;
  for (const auto field : overlayPolicyFields)
    if (value(changes, field)) ++count;
  return count;
}
bool OverlayPolicyEditor::changed(const OverlayPolicyEdit& edit, const OverlayPolicyField field) const {
  return value(pendingChanges(edit), field).has_value();
}
OverlayPolicyIssue OverlayPolicyEditor::disabledReason(const OverlayPolicyEdit& edit, const OverlayPolicyField field) const {
  if (!m_snapshot->uwfAvailable) return OverlayPolicyIssue::FlagsUnavailable;
  if (readOnly()) return OverlayPolicyIssue::AdministratorRequired;
  if (!core::hormAllowsChanges(m_snapshot->runtime.hormEnabled)) return OverlayPolicyIssue::HormActive;
  if (!m_controlsEnabled) return OverlayPolicyIssue::WritesBlocked;
  if (edit.generation != m_generation) return OverlayPolicyIssue::StaleEdit;
  const auto enabled = value(edit.values, field);
  const auto type = targetType(edit);
  if (field == OverlayPolicyField::Reset) {
    if (baseline().resetPersistentState.isUnsupported()) return OverlayPolicyIssue::ResetUnsupported;
    if (!baseline().resetMode()) return OverlayPolicyIssue::ResetUnknown;
    const auto issue = overlayResetCurrentIssue(baseline());
    if (issue != OverlayPolicyIssue::None) return issue;
    if (enabled == false && (type != core::OverlayType::Disk || edit.values.persistent != true)) return OverlayPolicyIssue::NextPersistentRequired;
  } else {
    if (!enabled) return OverlayPolicyIssue::FlagsUnavailable;
    const auto issue = overlayCurrentFilterOffIssue(baseline());
    if (issue != OverlayPolicyIssue::None) return issue;
    if (field == OverlayPolicyField::Persistent) {
      if (*enabled && edit.values.reset == PersistentReset::Clear) return OverlayPolicyIssue::NextPersistentRequired;
      if (!*enabled && type != core::OverlayType::Disk) return OverlayPolicyIssue::PersistentNeedsDisk;
    }
    if (field == OverlayPolicyField::ReadOnlyMedia && !*enabled) {
      if (type != core::OverlayType::RAM) return OverlayPolicyIssue::MediaNeedsRam;
    }
  }
  return OverlayPolicyIssue::None;
}
std::vector<OverlayPolicyIssue> OverlayPolicyEditor::conflicts(const OverlayPolicyEdit& edit) const {
  if (edit.generation != m_generation) return {OverlayPolicyIssue::StaleEdit};
  std::vector<OverlayPolicyIssue> result;
  for (const auto& conflict : validateOverlayPolicyPlan(plan(edit)).conflicts) result.push_back(conflict.issue);
  return result;
}
bool OverlayPolicyEditor::canCommit(const OverlayPolicyEdit& edit) const {
  if (!editingAllowed() || !conflicts(edit).empty()) return false;
  return (!edit.intent.reset || baseline().resetMode()) && (edit.intent.flagMask() == 0 || baseline().next.flags.isAvailable());
}
bool OverlayPolicyEditor::commit(const OverlayPolicyEdit& edit) {
  if (!canCommit(edit)) return false;
  const auto previous = m_intent;
  setIntent(edit.intent);
  if (previous != m_intent) notifyDraftChanged();
  return true;
}
bool OverlayPolicyEditor::editingAllowed() const {
  return available() && m_snapshot->uwfAvailable && !readOnly() && m_controlsEnabled && core::hormAllowsChanges(m_snapshot->runtime.hormEnabled);
}
bool OverlayPolicyEditor::importChanges(const OverlayPolicyDelta& changes) {
  if (!editingAllowed()) return false;
  if ((changes.passthrough || changes.persistent || changes.readOnlyMedia) && !baseline().next.flags.isAvailable()) return false;
  if (changes.reset && !baseline().resetMode()) return false;
  const auto previous = m_intent;
  editIntent(changes);
  if (previous != m_intent) notifyDraftChanged();
  return true;
}
}  // namespace uwf::app
#include "moc_OverlayPolicyEditor.cpp"
