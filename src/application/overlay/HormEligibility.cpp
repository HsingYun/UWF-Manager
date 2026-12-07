// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/overlay/HormEligibility.h"

#include "domain/uwf/model/UwfModel.h"

namespace uwf::app {
HormEligibility evaluateHormEligibility(const OverlayMaintenanceDetails& snapshot, const OverlayPolicySession& current,
                                        const core::IndividualCommitState& runtime, const bool enabled) {
  const auto filterEnabled = current.filterEnabled.observedValue();
  const auto overlayType = current.overlayType.observedValue();
  const auto flags = current.flags.observedValue();
  std::optional<bool> rom;
  const bool incompatibleType = overlayType && core::overlayTypeFromValue(overlayType) != core::OverlayType::RAM;
  const bool incompatibleFlags = flags && flags->raw != OverlayFlags::ReadOnlyMedia;
  if (incompatibleType || incompatibleFlags)
    rom = false;
  else if (overlayType && flags)
    rom = true;
  HormEligibility result{{filterEnabled, rom, snapshot.horm.hibernationAvailable, snapshot.horm.allVolumesProtected}};
  const auto reject = [&](const HormIssue issue, const std::optional<HormRequirement> requirement = {}) {
    result.issue = issue;
    result.blockingRequirement = requirement;
    return result;
  };
  if (!snapshot.capabilities.horm.canAttempt()) return reject(HormIssue::Unsupported);
  if (!runtime.hormEnabled) return reject(HormIssue::StateUnknown);
  // Disabling and already-matching requests must not inherit enable checks.
  if (!enabled || *runtime.hormEnabled) return result;
  // An inactive filter has no control device or active-volume observations.
  // Report the known prerequisite before requiring those runtime facts.
  if (filterEnabled == false) return reject(HormIssue::FilterDisabled, HormRequirement::FilterEnabled);
  if (runtime.fullCommitActive()) return reject(HormIssue::FullCommitActive);
  if (runtime.romDisposition && *runtime.romDisposition != 0) return reject(HormIssue::ProtectionStateChanged);
  if (incompatibleType) return reject(HormIssue::OverlayNotRam, HormRequirement::ReadOnlyMedia);
  if (incompatibleFlags) return reject(HormIssue::ConfigurationIncompatible, HormRequirement::ReadOnlyMedia);
  if (snapshot.horm.hibernationAvailable == false) return reject(HormIssue::HibernationUnavailable, HormRequirement::Hibernation);
  if (snapshot.horm.allVolumesProtected == false) return reject(HormIssue::VolumesUnprotected, HormRequirement::VolumeProtection);
  if (!runtime.romDisposition) return reject(HormIssue::PrerequisitesUnknown);
  for (std::size_t index = 0; index != result.requirements.size(); ++index)
    if (!result.requirements[index]) return reject(HormIssue::PrerequisitesUnknown, static_cast<HormRequirement>(index));
  return result;
}
}  // namespace uwf::app
