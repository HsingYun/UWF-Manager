// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>

#include "application/configuration/editing/ConfigurationDraft.h"
#include "application/configuration/editing/ConfigurationState.h"
#include "application/configuration/editing/EditorUpdate.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"

namespace uwf::app {

enum class GlobalEditOutcome { Applied, Unchanged, Rejected };
struct GlobalEditResult {
  GlobalEditOutcome outcome;
  QString reason;
};

class GlobalConfigurationEditor final : public QObject {
  Q_OBJECT
 public:
  struct Range {
    uint32_t minimum = 0;
    uint32_t maximum = std::numeric_limits<uint32_t>::max();
  };

  explicit GlobalConfigurationEditor(uint32_t totalRamMb = 0, std::shared_ptr<app::GlobalConfigurationState> state = {}, QObject* parent = nullptr);

  void reset(const core::SessionSnapshot& next);
  // Rebase an already reviewed target without treating it as a new UI edit.
  void restoreChanges(std::optional<bool> filterEnabled, const core::OverlayConfigDelta& overlay, std::optional<uint32_t> requestedWarningMb = std::nullopt);
  [[nodiscard]] std::optional<uint32_t> requestedWarningMb() const { return m_requestedWarningMb; }
  void setAvailable(bool available);
  void setControlsEnabled(bool enabled);
  void setOverlayConfigLocked(bool locked);
  void setDiskStorageStaged(bool staged);
  void setMode(core::ConfigurationModeState mode);
  [[nodiscard]] bool controlsEnabled() const { return m_available && m_controlsEnabled; }
  [[nodiscard]] bool editingAllowed() const { return controlsEnabled(); }
  [[nodiscard]] bool overlayStorageEditingAllowed() const { return editingAllowed() && !m_overlayConfigLocked; }
  [[nodiscard]] bool thresholdEditingAllowed() const {
    return editingAllowed() && core::configurationWriteRestriction(m_mode, core::ConfigurationWrite::Threshold) == core::ConfigurationWriteRestriction::None;
  }
  [[nodiscard]] QString thresholdRestriction() const;
  [[nodiscard]] QString overlayStorageRestriction() const;
  [[nodiscard]] bool available() const { return m_available; }
  [[nodiscard]] const core::ConfigurationModeState& mode() const { return m_mode; }
  [[nodiscard]] bool overlayConfigLocked() const { return m_overlayConfigLocked; }
  [[nodiscard]] uint32_t totalRamMb() const { return m_totalRamMb; }
  [[nodiscard]] const app::GlobalConfigurationDraft& draft() const { return m_draft; }
  [[nodiscard]] Range maximumRange() const { return m_maximumRange; }
  [[nodiscard]] Range warningRange() const { return m_warningRange; }
  [[nodiscard]] Range criticalRange() const { return m_criticalRange; }
  [[nodiscard]] std::optional<bool> pendingFilterEnabled() const;
  [[nodiscard]] core::OverlayConfigDelta pendingOverlay() const;

  void editFilterEnabled(bool value);
  void editOverlayType(core::OverlayType value);
  void editMaximumSize(int64_t value);
  void editWarningThreshold(int64_t value);
  void editCriticalThreshold(int64_t value);

  GlobalEditResult importFilterEnabled(bool value);
  GlobalEditResult importOverlayType(core::OverlayType value);
  GlobalEditResult importOverlayMaxMb(uint32_t value);
  GlobalEditResult importOverlayWarnMb(uint32_t value);
  GlobalEditResult importOverlayCritMb(uint32_t value);
  void finishImport();

  using Update = EditorUpdate<GlobalConfigurationEditor, &GlobalConfigurationEditor::controlsEnabled, &GlobalConfigurationEditor::thresholdEditingAllowed>;
  [[nodiscard]] Update beginUpdate();

 signals:
  void availabilityChanged();
  void stateChanged();
  void pendingChanged();

 private:
  void updateRanges();
  void normalize();
  void publishEdit();
  GlobalEditResult importNumber(uint32_t value, uint32_t& target, Range& range, const QString& restriction);

  std::shared_ptr<app::GlobalConfigurationState> m_state;
  app::GlobalConfigurationDraft& m_draft;
  std::optional<uint32_t> m_requestedWarningMb;
  Range m_maximumRange;
  Range m_warningRange;
  Range m_criticalRange;
  uint32_t m_totalRamMb;
  bool& m_available;
  bool m_controlsEnabled = true;
  bool m_overlayConfigLocked = false;
  bool m_diskStorageStaged = false;
  core::ConfigurationModeState m_mode{false, {}, {}};
};

}  // namespace uwf::app
