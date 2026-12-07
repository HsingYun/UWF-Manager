// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QObject>

#include "application/configuration/editing/ConfigurationDraft.h"
#include "application/configuration/editing/ConfigurationState.h"

namespace uwf::app {

struct VolumeResetInput {
  const core::VolumeRecord* current = nullptr;
  const core::VolumeRecord* next = nullptr;
  bool available = true;
  const core::VolumeInfo* physical = nullptr;
  bool nextBaselineKnown = true;
};

class VolumeStatusEditor final : public QObject {
  Q_OBJECT
 public:
  explicit VolumeStatusEditor(std::shared_ptr<app::VolumeConfigurationState> state = {}, QObject* parent = nullptr);
  [[nodiscard]] std::optional<bool> currentProtection() const { return m_currentProtection; }
  void reset(const VolumeResetInput& input);
  void setUnsupported();
  void setControlsEnabled(bool enabled);
  [[nodiscard]] bool editingAllowed() const {
    return m_controlsEnabled && (!m_state->identityOnly || !m_state->draft.protectionTarget.empty()) && m_draft.hasTarget;
  }
  [[nodiscard]] bool controlsEnabled() const { return editingAllowed() && (m_draft.hasConfiguration || m_registrationEligible || !m_draft.baselineProtected); }
  [[nodiscard]] bool driveLetterBindingAllowed() const { return !m_state->identityOnly; }
  [[nodiscard]] bool bindingEnabled() const {
    return controlsEnabled() && m_draft.hasPlannedConfiguration() &&
           (!m_state->identityOnly || m_draft.binding != core::VolumeBinding::VolumeId || m_draft.baselineBinding != core::VolumeBinding::VolumeId);
  }
  [[nodiscard]] const app::VolumeConfigurationDraft& draft() const { return m_draft; }
  [[nodiscard]] std::optional<bool> pendingProtection() const { return m_draft.pendingProtection(); }
  [[nodiscard]] std::optional<core::VolumeBinding> pendingBinding() const { return m_draft.pendingBinding(); }
  bool editProtection(bool value, std::optional<std::string> explicitTarget = {});
  void setBulkProtection(const VolumeBulkProtection& value, bool resetOverrides = false);
  bool editBinding(core::VolumeBinding value);

 signals:
  void availabilityChanged();
  void stateChanged();
  void pendingChanged();

 private:
  std::shared_ptr<app::VolumeConfigurationState> m_state;
  app::VolumeConfigurationDraft& m_draft;
  bool m_controlsEnabled = true;
  std::optional<bool> m_currentProtection;
  bool m_registrationEligible = false;
};

}  // namespace uwf::app
