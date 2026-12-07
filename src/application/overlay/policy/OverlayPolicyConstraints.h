// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <vector>

#include "application/overlay/contracts/OverlayPolicy.h"

namespace uwf::app {
enum class OverlayPolicyIssue {
  None,
  AdministratorRequired,
  WritesBlocked,
  HormActive,
  CurrentFilterMustBeOff,
  FlagsUnavailable,
  ResetUnsupported,
  ResetUnknown,
  CurrentPersistentRequired,
  NextPersistentRequired,
  PersistentNeedsDisk,
  MediaNeedsRam,
  StaleEdit
};

struct OverlayPolicyConflict {
  OverlayPolicyIssue issue;
  OverlayPolicyFailure failure;
};
struct OverlayPolicyValidation {
  std::vector<OverlayPolicyConflict> conflicts;
  [[nodiscard]] bool valid() const { return conflicts.empty(); }
  void requireValid() const;
};

[[nodiscard]] OverlayPolicyDelta overlayPolicyValues(const OverlayPolicySnapshot& baseline, const OverlayPolicyDelta& delta = {});
[[nodiscard]] OverlayPolicyDelta overlayPolicyChanges(const OverlayPolicySnapshot& baseline, const OverlayPolicyDelta& values);
// A missing current-session observation cannot satisfy a filter-off prerequisite.
[[nodiscard]] OverlayPolicyIssue overlayCurrentFilterOffIssue(const OverlayPolicySnapshot& baseline);
// Reset and cancellation both require a running persistent disk overlay.
[[nodiscard]] OverlayPolicyIssue overlayResetCurrentIssue(const OverlayPolicySnapshot& baseline);
// Product rules, shared by editing, review and execution. These are not
// additional claims about undocumented native provider preconditions.
// Admission and presentation consume the same rule result. Each conflict keeps
// its precise prerequisite and provider diagnostics instead of reinterpreting
// a presentation issue when execution starts.
[[nodiscard]] OverlayPolicyValidation validateOverlayPolicyTarget(const OverlayPolicySnapshot& baseline, const OverlayConfigurationTarget& target,
                                                                  const OverlayPolicyDelta& changes, bool structuralChange);
[[nodiscard]] OverlayPolicyValidation validateOverlayPolicyUpdate(const OverlayPolicySnapshot& baseline, const OverlayPolicyDelta& changes);
void requireOverlayBaseline(OverlayProperty node, std::int64_t observed, std::int64_t reviewed);
[[nodiscard]] bool clearRequiresNextPersistence(const OverlayPolicySnapshot& baseline, const OverlayPolicyDelta& changes, std::uint32_t affectedFlags);
}  // namespace uwf::app
