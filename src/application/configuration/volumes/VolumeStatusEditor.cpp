// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/volumes/VolumeStatusEditor.h"

#include <QPointer>
#include <utility>

namespace uwf::app {

VolumeStatusEditor::VolumeStatusEditor(std::shared_ptr<app::VolumeConfigurationState> state, QObject* parent)
    : QObject(parent), m_state(state ? std::move(state) : std::make_shared<app::VolumeConfigurationState>()), m_draft(m_state->draft) {}

void VolumeStatusEditor::setControlsEnabled(bool enabled) {
  if (m_controlsEnabled == enabled) return;
  m_controlsEnabled = enabled;
  emit availabilityChanged();
}
void VolumeStatusEditor::reset(const VolumeResetInput& input) {
  m_currentProtection = input.available && input.current ? std::optional<bool>(input.current->isProtected) : std::nullopt;
  m_registrationEligible = input.physical && core::canRegisterVolume(*input.physical);
  m_draft.supported = true;
  m_draft.hasTarget = input.available && (input.current || input.next || m_registrationEligible || !input.nextBaselineKnown);
  // Current membership establishes a target and a current observation, never
  // a Next baseline: removing a registration leaves Current unchanged.
  // When a partial Next inventory neither lists nor confirms absence for this
  // volume, leave baselineProtected unknown so explicit imports (e.g. unprotect)
  // are never silently treated as already in the target state.
  m_draft.hasConfiguration = input.next != nullptr;
  m_draft.baselineProtected = input.next ? std::optional<bool>(input.next->isProtected) : input.nextBaselineKnown ? std::optional<bool>(false) : std::nullopt;
  m_draft.baselineBinding = input.next ? input.next->binding : m_state->identityOnly ? core::VolumeBinding::VolumeId : core::VolumeBinding::DriveLetter;
  // A missing Next registration starts with the page default. An explicit
  // import retains its own creation selector when protection is staged.
  m_draft.requestedProtection.reset();
  m_draft.binding = m_draft.baselineBinding;
  m_draft.bulkProtection = {};
  const QPointer self(this);
  emit stateChanged();
  if (self) emit availabilityChanged();
}

void VolumeStatusEditor::setUnsupported() {
  if (!m_draft.supported && !m_draft.hasTarget) return;
  m_currentProtection.reset();
  m_registrationEligible = false;
  m_draft.supported = false;
  m_draft.hasTarget = false;
  m_draft.hasConfiguration = false;
  const QPointer self(this);
  emit stateChanged();
  if (self) emit availabilityChanged();
}

bool VolumeStatusEditor::editProtection(const bool value, std::optional<std::string> explicitTarget) {
  if (!m_draft.supported || !controlsEnabled() || m_draft.requestedProtection == value) return false;
  const auto requested = m_draft.protectionOverride(value);
  if (m_draft.requestedProtection == requested) return false;
  const auto bindingWasEnabled = bindingEnabled();
  if (!m_draft.hasConfiguration && explicitTarget) {
    if (value && !m_draft.hasPlannedConfiguration()) {
      m_draft.protectionTarget = std::move(*explicitTarget);
      m_draft.binding = m_draft.creationBinding();
    } else if (!value) {
      m_draft.protectionTarget = std::move(*explicitTarget);
    }
  }
  m_draft.requestedProtection = requested;
  if (!m_draft.hasPlannedConfiguration()) m_draft.binding = m_draft.baselineBinding;
  const QPointer self(this);
  emit stateChanged();
  if (!self) return true;
  if (bindingEnabled() != bindingWasEnabled) emit availabilityChanged();
  if (self) emit pendingChanged();
  return true;
}

void VolumeStatusEditor::setBulkProtection(const VolumeBulkProtection& value, const bool resetOverrides) {
  if (m_draft.bulkProtection == value && !resetOverrides) return;
  const auto previous = m_draft.bulkProtection.confirmed();
  const auto confirmed = value.confirmed();
  const bool preserveBinding = m_draft.pendingBinding().has_value() || (!m_draft.hasConfiguration && m_draft.requestedProtection == true);
  m_draft.bulkProtection = value;
  if (resetOverrides && m_draft.bulkReplacesRequestedProtection(value)) m_draft.requestedProtection.reset();
  if (!m_draft.hasConfiguration && !preserveBinding) {
    if (confirmed == true && previous != true)
      m_draft.binding = core::VolumeBinding::VolumeId;
    else if (confirmed != true && previous == true && m_draft.binding == core::VolumeBinding::VolumeId)
      m_draft.binding = m_draft.creationBinding();
  }
  const QPointer self(this);
  emit stateChanged();
  if (!self) return;
  emit availabilityChanged();
  if (self) emit pendingChanged();
}

bool VolumeStatusEditor::editBinding(const core::VolumeBinding value) {
  if (!bindingEnabled() || m_draft.binding == value) return false;
  if (value == core::VolumeBinding::DriveLetter && !driveLetterBindingAllowed()) return false;
  m_draft.binding = value;
  const QPointer self(this);
  emit stateChanged();
  if (self) emit pendingChanged();
  return true;
}

}  // namespace uwf::app

#include "moc_VolumeStatusEditor.cpp"
