// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/overlay/contracts/OverlayPolicy.h"

#include "domain/uwf/policies/CommitPolicy.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"

namespace uwf::app {
namespace {
std::optional<bool> persistentDisk(const OverlayPolicySession& session) {
  const auto type = core::overlayTypeFromValue(session.overlayType.observedValue());
  const auto flags = session.flags.observedValue();
  if (type == core::OverlayType::Unknown || !flags) return std::nullopt;
  return type == core::OverlayType::Disk && flags->persistent();
}

}  // namespace

void OverlayPolicySnapshot::fillUnobserved(const OverlayPolicySnapshot& other) {
  const auto fill = [](auto& field, const auto& additional) {
    if (field.isUnobserved()) field = additional;
  };
  const auto fillSession = [&](auto& fields, const auto& additional) {
    fill(fields.filterEnabled, additional.filterEnabled);
    fill(fields.overlayType, additional.overlayType);
    fill(fields.flags, additional.flags);
  };
  fillSession(current, other.current);
  fillSession(next, other.next);
  fill(resetPersistentState, other.resetPersistentState);
}
core::IndividualCommitState OverlayPolicySnapshot::currentCommitState(core::IndividualCommitState runtime) const {
  if (const auto* flags = current.flags.valuePtr())
    runtime.overlayFlags = core::ObservedOverlayFlags::observed(flags->raw);
  else if (current.flags.isFailed() && !runtime.overlayFlags.hasValue())
    runtime.overlayFlags = core::ObservedOverlayFlags::unknown();
  else if (current.flags.isUnsupported() && runtime.overlayFlags.isUnknown())
    runtime.overlayFlags = core::ObservedOverlayFlags::unsupported();
  if (const auto type = core::overlayTypeFromValue(current.overlayType.observedValue()); type != core::OverlayType::Unknown) runtime.currentOverlayType = type;
  return runtime;
}
core::ConfigurationModeState OverlayPolicySnapshot::configurationModeState(const core::UwfSnapshot& snapshot) const {
  auto mode = core::configurationModeState(snapshot);
  mode.runtime = currentCommitState(mode.runtime);
  return mode;
}
bool OverlayPolicySnapshot::supportsNextExclusionDurability(const core::UwfSnapshot& snapshot) const noexcept {
  return !snapshot.runtime.currentOverlayFlags.isUnsupported() && !current.flags.isUnsupported() && !next.flags.isUnsupported();
}
std::optional<PersistentReset> OverlayPolicySnapshot::resetMode() const {
  const auto reset = resetPersistentState.observedValue();
  if (!reset) return std::nullopt;
  switch (*reset) {
    case 0:
      return PersistentReset::Preserve;
    case 1:
      return PersistentReset::Clear;
    case 255:
      return PersistentReset::UseSavedMode;
    default:
      return std::nullopt;
  }
}

std::optional<bool> OverlayPolicySnapshot::currentPersistentDisk() const { return persistentDisk(current); }

bool OverlayPolicySnapshot::preservesOverlayData() const {
  const auto* currentFlags = current.flags.valuePtr();
  const auto* nextFlags = next.flags.valuePtr();
  return transportAvailable && current.filterEnabled.observedValue() == true && next.filterEnabled.observedValue() == true &&
         current.overlayType.isAvailable() && currentFlags != nullptr && next.overlayType.isAvailable() && nextFlags != nullptr &&
         currentPersistentDisk() == true && persistentDisk(next) == true && !currentFlags->readOnlyMedia() && !nextFlags->readOnlyMedia() &&
         resetPersistentState.isAvailable() && resetMode() == PersistentReset::Preserve;
}

std::uint32_t OverlayPolicyDelta::flagMask() const {
  return (passthrough ? OverlayFlags::Passthrough : 0u) | (persistent ? OverlayFlags::Persistent : 0u) | (readOnlyMedia ? OverlayFlags::ReadOnlyMedia : 0u);
}
std::uint32_t OverlayPolicyDelta::applyFlags(std::uint32_t baseline) const {
  const auto merge = [&](std::uint32_t bit, const std::optional<bool> value) {
    if (value) baseline = *value ? baseline | bit : baseline & ~bit;
  };
  merge(OverlayFlags::Passthrough, passthrough);
  merge(OverlayFlags::Persistent, persistent);
  merge(OverlayFlags::ReadOnlyMedia, readOnlyMedia);
  return baseline;
}
bool OverlayPolicyDelta::empty() const { return !passthrough && !persistent && !readOnlyMedia && !reset; }

}  // namespace uwf::app
