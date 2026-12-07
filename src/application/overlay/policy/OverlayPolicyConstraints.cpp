// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/overlay/policy/OverlayPolicyConstraints.h"

#include <utility>

namespace uwf::app {
namespace {
OverlayPolicyConflict policyConflict(const OverlayPolicyIssue issue, const OverlayProperty node, const char* message,
                                     const OperationFailureKind kind = OperationFailureKind::InvalidArgument) {
  return {issue, {.origin = OverlayPolicyFailureOrigin::Policy, .kind = kind, .node = node, .operation = "ValidateOverlayPolicy", .message = message}};
}
template <typename T>
OverlayPolicyConflict unavailable(const PolicyObservation<T>& field, const OverlayProperty node) {
  if (const auto* failure = field.failure()) return {OverlayPolicyIssue::FlagsUnavailable, *failure};
  if (field.isUnsupported())
    return policyConflict(OverlayPolicyIssue::FlagsUnavailable, node, "Overlay flags are not supported by the active UWF backend",
                          OperationFailureKind::Unsupported);
  return policyConflict(OverlayPolicyIssue::FlagsUnavailable, node, "Required overlay baseline has not been observed");
}
std::optional<OverlayPolicyConflict> currentFilterOffConflict(const OverlayPolicySnapshot& baseline) {
  const auto* enabled = baseline.current.filterEnabled.valuePtr();
  if (!enabled) return unavailable(baseline.current.filterEnabled, OverlayProperty::CurrentFilterEnabled);
  if (*enabled)
    return policyConflict(OverlayPolicyIssue::CurrentFilterMustBeOff, OverlayProperty::CurrentFilterEnabled,
                          "Changing overlay flags requires current-session UWF disabled; a next-session disable is insufficient");
  return {};
}
std::optional<OverlayPolicyConflict> resetCurrentConflict(const OverlayPolicySnapshot& baseline) {
  const auto* enabled = baseline.current.filterEnabled.valuePtr();
  if (!enabled) return unavailable(baseline.current.filterEnabled, OverlayProperty::CurrentFilterEnabled);
  if (!baseline.current.overlayType.isAvailable()) return unavailable(baseline.current.overlayType, OverlayProperty::CurrentOverlayType);
  if (!baseline.current.flags.isAvailable()) return unavailable(baseline.current.flags, OverlayProperty::CurrentOverlayFlags);
  if (!*enabled || baseline.currentPersistentDisk() != true)
    return policyConflict(OverlayPolicyIssue::CurrentPersistentRequired, OverlayProperty::ResetPersistentState,
                          "Changing the persistent reset request requires UWF enabled with a current persistent Disk overlay");
  return {};
}
OverlayPolicyDelta targetValues(const OverlayPolicySnapshot& baseline, const OverlayPolicyDelta& changes, const std::optional<OverlayFlags> flags) {
  auto values = overlayPolicyValues(baseline, changes);
  if (flags) {
    values.passthrough = flags->passthrough();
    values.persistent = flags->persistent();
    values.readOnlyMedia = flags->readOnlyMedia();
  }
  return values;
}
}  // namespace

OverlayPolicyValidation validateOverlayPolicyTarget(const OverlayPolicySnapshot& baseline, const OverlayConfigurationTarget& target,
                                                    const OverlayPolicyDelta& changes, const bool structuralChange) {
  OverlayPolicyValidation result;
  const auto type = target.overlay.type;
  const auto values = targetValues(baseline, changes, target.flags);
  if (changes.reset && *changes.reset != PersistentReset::Clear && *changes.reset != PersistentReset::Preserve) {
    const bool saved = *changes.reset == PersistentReset::UseSavedMode;
    result.conflicts.push_back(policyConflict(OverlayPolicyIssue::ResetUnsupported, OverlayProperty::ResetPersistentState,
                                              saved ? "Reset selector 255 is read-only in this application" : "Invalid reset selector",
                                              saved ? OperationFailureKind::Unsupported : OperationFailureKind::InvalidArgument));
    return result;
  }
  if (changes.reset && !baseline.resetPersistentState.isAvailable()) {
    result.conflicts.push_back(unavailable(baseline.resetPersistentState, OverlayProperty::ResetPersistentState));
    return result;
  }
  const bool touchesFlags = (changes.flagMask() | target.flagMask) != 0;
  const bool flagsExempt = target.allowUnsupportedFlags && changes.flagMask() == 0 && baseline.next.flags.isUnsupported();
  if (touchesFlags && !flagsExempt && !baseline.next.flags.isAvailable()) {
    result.conflicts.push_back(unavailable(baseline.next.flags, OverlayProperty::NextOverlayFlags));
    return result;
  }
  if (structuralChange || touchesFlags)
    if (auto conflict = currentFilterOffConflict(baseline)) result.conflicts.push_back(std::move(*conflict));
  const bool needsPersistence = clearRequiresNextPersistence(baseline, changes, target.flagMask);
  const bool needsRam = values.readOnlyMedia == true && (structuralChange || changes.readOnlyMedia == true || needsPersistence);
  if ((changes.persistent == true || needsRam || needsPersistence) && !baseline.next.overlayType.isAvailable()) {
    result.conflicts.push_back(unavailable(baseline.next.overlayType, OverlayProperty::NextOverlayType));
    return result;
  }
  if (changes.persistent == true && type != core::OverlayType::Disk)
    result.conflicts.push_back(
        policyConflict(OverlayPolicyIssue::PersistentNeedsDisk, OverlayProperty::NextOverlayFlags, "Explicitly enabling Persistent requires a Disk overlay"));
  if (needsRam && type != core::OverlayType::RAM)
    result.conflicts.push_back(policyConflict(OverlayPolicyIssue::MediaNeedsRam, OverlayProperty::NextOverlayFlags,
                                              "Read-Only Media requires RAM; explicitly disable it before targeting Disk"));
  if (changes.reset)
    if (auto conflict = resetCurrentConflict(baseline)) result.conflicts.push_back(std::move(*conflict));
  if (needsPersistence && !baseline.next.flags.isAvailable())
    result.conflicts.push_back(unavailable(baseline.next.flags, OverlayProperty::NextOverlayFlags));
  else if (needsPersistence && (type != core::OverlayType::Disk || values.persistent != true))
    result.conflicts.push_back(policyConflict(OverlayPolicyIssue::NextPersistentRequired, OverlayProperty::ResetPersistentState,
                                              "A scheduled clear requires next-session persistent Disk overlay; explicitly cancel the clear first"));
  return result;
}

void OverlayPolicyValidation::requireValid() const {
  if (!valid()) throw OverlayPolicyError(conflicts.front().failure);
}

void requireOverlayBaseline(const OverlayProperty node, const std::int64_t observed, const std::int64_t reviewed) {
  if (observed != reviewed)
    throw OverlayPolicyError({.origin = OverlayPolicyFailureOrigin::Conflict,
                              .kind = OperationFailureKind::Conflict,
                              .node = node,
                              .operation = "VerifyConfiguration",
                              .message = "UWF value changed since the reviewed baseline"});
}

OverlayPolicyDelta overlayPolicyValues(const OverlayPolicySnapshot& baseline, const OverlayPolicyDelta& delta) {
  OverlayPolicyDelta values;
  if (const auto* flags = baseline.next.flags.valuePtr()) {
    values.passthrough = flags->passthrough();
    values.persistent = flags->persistent();
    values.readOnlyMedia = flags->readOnlyMedia();
  }
  if (baseline.resetPersistentState.isAvailable()) {
    const auto mode = baseline.resetMode();
    if (mode == PersistentReset::Clear || mode == PersistentReset::Preserve) values.reset = mode;
  }
  if (delta.passthrough) values.passthrough = delta.passthrough;
  if (delta.persistent) values.persistent = delta.persistent;
  if (delta.readOnlyMedia) values.readOnlyMedia = delta.readOnlyMedia;
  if (delta.reset) values.reset = delta.reset;
  return values;
}
OverlayPolicyDelta overlayPolicyChanges(const OverlayPolicySnapshot& baseline, const OverlayPolicyDelta& values) {
  auto changes = values;
  const auto original = overlayPolicyValues(baseline);
  if (changes.passthrough == original.passthrough) changes.passthrough.reset();
  if (changes.persistent == original.persistent) changes.persistent.reset();
  if (changes.readOnlyMedia == original.readOnlyMedia) changes.readOnlyMedia.reset();
  if (changes.reset == original.reset) changes.reset.reset();
  return changes;
}
OverlayPolicyIssue overlayCurrentFilterOffIssue(const OverlayPolicySnapshot& baseline) {
  const auto conflict = currentFilterOffConflict(baseline);
  return conflict ? conflict->issue : OverlayPolicyIssue::None;
}
OverlayPolicyIssue overlayResetCurrentIssue(const OverlayPolicySnapshot& baseline) {
  const auto conflict = resetCurrentConflict(baseline);
  return conflict ? conflict->issue : OverlayPolicyIssue::None;
}
OverlayPolicyValidation validateOverlayPolicyUpdate(const OverlayPolicySnapshot& baseline, const OverlayPolicyDelta& changes) {
  const OverlayConfigurationTarget target{.overlay = {.type = core::overlayTypeFromValue(baseline.next.overlayType.observedValue())},
                                          .flagMask = changes.flagMask()};
  return validateOverlayPolicyTarget(baseline, target, changes, false);
}
bool clearRequiresNextPersistence(const OverlayPolicySnapshot& baseline, const OverlayPolicyDelta& changes, const std::uint32_t affectedFlags) {
  const auto reset = changes.reset ? changes.reset : baseline.resetMode();
  return reset == PersistentReset::Clear && ((changes.reset && changes.reset != baseline.resetMode()) || (affectedFlags & OverlayFlags::Persistent));
}
}  // namespace uwf::app
