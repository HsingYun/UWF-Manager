// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/configuration/editing/EditorUpdate.h"
#include "application/overlay/contracts/OverlayPolicy.h"
#include "application/overlay/policy/OverlayPolicyConstraints.h"
#include "domain/uwf/model/UwfModel.h"

namespace uwf::app {
class OverlayMaintenanceEditor;

enum class OverlayPolicyField { Passthrough, Persistent, Reset, ReadOnlyMedia };
inline constexpr std::array overlayPolicyFields{OverlayPolicyField::Passthrough, OverlayPolicyField::Persistent, OverlayPolicyField::Reset,
                                                OverlayPolicyField::ReadOnlyMedia};
struct OverlayPolicyEdit {
  std::uint64_t generation = 0;
  // Derived presentation; only intent is merged back into the shared draft.
  OverlayPolicyDelta values;
  OverlayPolicyDelta intent;
  // A modal transaction projects its private maintenance choices without
  // changing the shared editor's context.
  OverlayMaintenanceChanges maintenance;
};

// Editing is independent of transport and translation. Modal transactions use
// commit(); command batches use importChanges(). Both honor the same admission.
class OverlayPolicyEditor final : public QObject {
  Q_OBJECT
 public:
  struct Snapshot {
    OverlayPolicySnapshot baseline;
    OverlayPolicyDelta intent;
    std::shared_ptr<const core::UwfSnapshot> snapshot;
    core::OverlayConfigDelta overlayChanges;
    std::uint64_t generation = 0;
    bool controlsEnabled = true;
  };
  explicit OverlayPolicyEditor(QObject* parent = nullptr) : QObject(parent) {}
  [[nodiscard]] Snapshot captureSnapshot() const;
  void restoreSnapshot(Snapshot snapshot);
  void reset(OverlayPolicySnapshot policy, const core::UwfSnapshot& snapshot);
  void rebaseBaseline(OverlayPolicySnapshot policy, const core::UwfSnapshot& snapshot);
  void restoreChanges(const OverlayPolicyDelta& changes);
  [[nodiscard]] const OverlayPolicyDelta& intent() const { return m_intent; }
  void setOverlayChanges(core::OverlayConfigDelta changes);
  void setMaintenanceEditor(std::shared_ptr<OverlayMaintenanceEditor> maintenance);
  void setControlsEnabled(bool enabled);
  [[nodiscard]] OverlayPolicyDelta pendingChanges() const;
  [[nodiscard]] const OverlayPolicySnapshot& baseline() const { return m_baseline; }
  [[nodiscard]] bool available() const { return baseline().transportAvailable; }
  [[nodiscard]] bool readOnly() const { return !m_snapshot->elevated; }
  [[nodiscard]] bool editingAllowed() const;
  [[nodiscard]] core::OverlayType targetType() const { return targetType(beginEdit()); }
  [[nodiscard]] core::OverlayType targetType(const OverlayPolicyEdit& edit) const;
  [[nodiscard]] core::OverlayConfig targetOverlay(const OverlayPolicyEdit& edit) const;
  [[nodiscard]] OverlayPolicyEdit beginEdit(bool baselineOnly = false) const;
  [[nodiscard]] OverlayPolicyEdit projectEdit(OverlayPolicyEdit edit, const OverlayMaintenanceChanges& maintenance) const;
  [[nodiscard]] bool changed(const OverlayPolicyEdit& edit, OverlayPolicyField field) const;
  [[nodiscard]] std::optional<bool> current(OverlayPolicyField field) const;
  [[nodiscard]] bool currentRomSuppressed() const;
  [[nodiscard]] static std::optional<bool> value(const OverlayPolicyDelta& values, OverlayPolicyField field);
  static void setValue(OverlayPolicyDelta& values, OverlayPolicyField field, std::optional<bool> value);
  static void setValue(OverlayPolicyEdit& edit, OverlayPolicyField field, bool value);
  [[nodiscard]] int pendingCount(const OverlayPolicyEdit& edit) const;
  [[nodiscard]] OverlayPolicyIssue disabledReason(const OverlayPolicyEdit& edit, OverlayPolicyField field) const;
  [[nodiscard]] std::vector<OverlayPolicyIssue> conflicts(const OverlayPolicyEdit& edit) const;
  [[nodiscard]] bool canCommit(const OverlayPolicyEdit& edit) const;
  bool commit(const OverlayPolicyEdit& edit);
  using BatchUpdate = BatchGuard<OverlayPolicyEditor>;
  [[nodiscard]] BatchUpdate beginBatch() { return BatchUpdate(*this); }
  // Import stages a batch whose cross-field policy is validated by the final
  // configuration plan. Admission and required observations still apply here.
  bool importChanges(const OverlayPolicyDelta& changes);

  using Update = EditorUpdate<OverlayPolicyEditor, &OverlayPolicyEditor::editingAllowed>;
  [[nodiscard]] Update beginUpdate();

 signals:
  void stateChanged();
  void pendingChanged();

 private:
  void notifyDraftChanged();
  friend class BatchGuard<OverlayPolicyEditor>;
  void beginBatchScope() { m_batch.begin(); }
  void finishBatch();
  [[nodiscard]] ConfigurationPlan plan(const OverlayPolicyEdit& edit, bool includeIntent = true) const;
  [[nodiscard]] OverlayPolicySnapshot structuralBaseline(const OverlayPolicyEdit& edit) const;
  [[nodiscard]] OverlayPolicyDelta pendingChanges(const OverlayPolicyEdit& edit) const;
  void editIntent(const OverlayPolicyDelta& changes);
  void setIntent(OverlayPolicyDelta intent);
  OverlayPolicySnapshot m_baseline;
  // Explicit choices survive structural changes even when equal to the
  // observed flags. The composite editor derives executable changes later.
  OverlayPolicyDelta m_intent;
  std::shared_ptr<const core::UwfSnapshot> m_snapshot = std::make_shared<const core::UwfSnapshot>();
  core::OverlayConfigDelta m_overlayChanges;
  std::shared_ptr<OverlayMaintenanceEditor> m_maintenance;
  std::uint64_t m_generation = 0;
  bool m_controlsEnabled = true;
  BatchState m_batch;
};
}  // namespace uwf::app
