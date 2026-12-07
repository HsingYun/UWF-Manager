// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <variant>

#include "application/configuration/editing/EditorUpdate.h"
#include "application/overlay/contracts/OverlayMaintenance.h"

namespace uwf::app {
class OverlayMaintenanceEditor final : public QObject {
  Q_OBJECT
 public:
  // Editor/session-specific restrictions not represented by MaintenanceValidationIssue.
  enum class EditIssue {
    DraftChanged,
    AdministratorRequired,
    SnapshotRequired,
    WritesBlocked,
    FullCommitStarted,
    ProtectionUnknown,
    CommitStateUnknown,
    NoEligibleStorageVolume,
    HormRequiresRestart,
    BulkProtectionRequiresRestart,
    ConfigurationNotPersistent,
    ConfigurationPersistenceUnverifiable
  };
  struct Restriction {
    std::variant<std::monostate, EditIssue, MaintenancePlanIssue, HormIssue> reason{};
    Restriction() = default;
    Restriction(EditIssue value) : reason(value) {}
    Restriction(MaintenancePlanIssue value) : reason(value) {}
    Restriction(HormIssue value) : reason(value) {}
    Restriction(MaintenanceValidationIssue value) : reason(std::visit([](const auto issue) -> decltype(reason) { return issue; }, value)) {}
    [[nodiscard]] bool empty() const { return std::holds_alternative<std::monostate>(reason); }
    template <typename T>
    [[nodiscard]] bool is(T expected) const {
      const auto* held = std::get_if<T>(&reason);
      return held && *held == expected;
    }
    bool operator==(const Restriction&) const = default;
  };
  explicit OverlayMaintenanceEditor(QObject* parent = nullptr) : QObject(parent) {}
  using Update = EditorUpdate<OverlayMaintenanceEditor>;
  [[nodiscard]] Update beginUpdate();
  [[nodiscard]] static std::shared_ptr<OverlayMaintenanceEditor> editDraft(std::shared_ptr<OverlayMaintenanceEditor> source);
  [[nodiscard]] const OverlayMaintenanceSnapshot& snapshot() const {
    static const OverlayMaintenanceSnapshot kEmpty{};
    return m_observation->snapshot ? *m_observation->snapshot : kEmpty;
  }
  [[nodiscard]] bool hasSnapshot() const { return m_observation->snapshot.has_value(); }
  [[nodiscard]] bool observationFailed() const {
    return hasSnapshot() && (!snapshot().readError.isEmpty() ||
                             (!snapshot().policy.current.filterEnabled.observedValue().has_value() && !snapshot().runtime.hormEnabled.has_value()));
  }
  [[nodiscard]] const OverlayMaintenanceChanges& draft() const { return m_draft; }
  [[nodiscard]] bool restartRequired() const { return m_observation->restartRequired; }
  [[nodiscard]] bool swapRestartRequired() const;
  [[nodiscard]] bool currentRomLoaded() const;
  [[nodiscard]] bool hormActive() const { return snapshot().runtime.hormEnabled == true; }
  [[nodiscard]] bool draftEdited() const;
  [[nodiscard]] bool draftConflicted() const;
  [[nodiscard]] Restriction draftCommitRestriction() const;
  [[nodiscard]] bool canCommitDraft() const;
  bool commitDraft();
  [[nodiscard]] Restriction fullCommitRestriction() const;
  [[nodiscard]] Restriction storageRestriction() const;
  struct HormEvaluation {
    HormEligibility eligibility;
    Restriction restriction;
  };
  [[nodiscard]] HormEvaluation evaluateHorm(bool enabled) const;
  [[nodiscard]] Restriction hormRestriction(bool enabled) const;
  [[nodiscard]] Restriction allVolumesProtectionRestriction(bool enabled) const;
  [[nodiscard]] HormEligibility hormEligibility(bool enabled) const;
  [[nodiscard]] bool canFullCommit() const { return fullCommitRestriction().empty(); }
  [[nodiscard]] bool canCreateSwap() const { return storageRestriction().empty(); }
  [[nodiscard]] bool canSetHorm(bool enabled) const { return hormRestriction(enabled).empty(); }
  void setInteractionContext(bool elevated, bool writesBlocked);
  bool stageFullCommit();
  bool unstageFullCommit();
  bool stageStorageLocation(const QString& volume);
  bool unstageStorageLocation();
  bool stageHorm(bool enabled);
  bool unstageHorm();
  bool stageAllVolumesProtection(bool enabled);
  void discardDraft();
  void replaceDraft(const OverlayMaintenanceChanges& draft);
  void reconcileAppliedDraft(const OverlayMaintenanceChanges& confirmed, const OverlayMaintenanceSnapshot& observed);
  void applySnapshot(OverlayMaintenanceSnapshot observed, const std::function<void()>& afterInstall = {});
  using BatchUpdate = BatchGuard<OverlayMaintenanceEditor>;
  [[nodiscard]] BatchUpdate beginBatch() { return BatchUpdate(*this); }
 signals:
  void stateChanged();
  void pendingChanged();
  // Semantic target changes are immediate, also inside notification batches.
  void bulkProtectionChanged(bool resetOverrides);
  void receiptApplied();

 private:
  struct Observation {
    std::optional<OverlayMaintenanceSnapshot> snapshot;
    bool elevated = false;
    bool writesBlocked = false;
    bool restartRequired = false;
    bool fullCommitObserved = false;
    bool swapConfigured = false;
  };
  explicit OverlayMaintenanceEditor(std::shared_ptr<OverlayMaintenanceEditor> source);
  void rebaseDraft();
  [[nodiscard]] Restriction commonRestriction() const;
  [[nodiscard]] bool storageVolumeEligible(const QString& volume) const;
  void adoptObservation(OverlayMaintenanceSnapshot observed, bool reconcileFullCommit);
  void publishDraft(const OverlayMaintenanceChanges& before, bool observedScope = false);
  void notifyDraftChanged();
  friend class BatchGuard<OverlayMaintenanceEditor>;
  void beginBatchScope() { m_batch.begin(); }
  void finishBatch();
  std::shared_ptr<Observation> m_observation = std::make_shared<Observation>();
  std::shared_ptr<OverlayMaintenanceEditor> m_source;
  OverlayMaintenanceChanges m_origin;
  OverlayMaintenanceChanges m_draft;
  BatchState m_batch;
};
}  // namespace uwf::app
