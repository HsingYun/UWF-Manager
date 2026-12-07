// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <optional>

#include "application/overlay/contracts/OverlayPolicy.h"
#include "application/staging/contracts/AutomaticCommitDisposition.h"
#include "domain/uwf/policies/CommitPolicy.h"

namespace uwf::app {

struct AutomaticCommitContext {
  OverlayPolicySnapshot overlay;
  core::IndividualCommitState runtime;
};

[[nodiscard]] inline AutomaticCommitDisposition automaticFileCommitDisposition(const AutomaticCommitContext& context,
                                                                               const std::optional<bool> currentProtected,
                                                                               const std::optional<bool> nextProtected) {
  const auto& overlay = context.overlay;
  if (!overlay.transportAvailable) return AutomaticCommitDisposition::Unavailable;
  const auto currentFilter = overlay.current.filterEnabled.observedValue();
  if (currentFilter == false) return AutomaticCommitDisposition::AlreadyPersistent;
  if (currentFilter != true) return AutomaticCommitDisposition::Unavailable;
  if (currentProtected == false) return AutomaticCommitDisposition::AlreadyPersistent;
  // Known unsupported modes pause automation before traversal. Unknown facts
  // remain failures; they never become a successful skipped operation.
  const auto runtime = overlay.currentCommitState(context.runtime);
  if (currentProtected != true || !runtime.hormEnabled) return AutomaticCommitDisposition::Unavailable;
  const auto mode = core::evaluateCommitRuntimeMode(runtime);
  if (mode == core::CommitRuntimeMode::HormActive) return AutomaticCommitDisposition::SkipHormActive;
  if (mode == core::CommitRuntimeMode::FullCommitActive) return AutomaticCommitDisposition::SkipFullCommit;
  // DisableHORM retains the HORM disposition bit until a fresh driver boot.
  // Manual commits keep their actual driver admission, but automation must not
  // silently resume during this maintenance transition (including service shutdown).
  if (runtime.hormTransitionPending()) return AutomaticCommitDisposition::SkipHormTransition;
  if (mode == core::CommitRuntimeMode::ReadOnlyMediaActive) return AutomaticCommitDisposition::SkipReadOnlyMedia;
  // Only retention depends on Next. Exiting ROM at the next startup cannot
  // make a Current ROM commit possible.
  if (nextProtected == true && overlay.preservesOverlayData()) return AutomaticCommitDisposition::SkipRetainedOverlay;
  if (mode == core::CommitRuntimeMode::OverlayFlagsUnsupported) {
    // Without OverlayFlags, require an observed control-device ROM disposition
    // so both FullCommit and HORM-transition-pending are confirmed inactive.
    return runtime.romDisposition.has_value() ? AutomaticCommitDisposition::CheckDurability : AutomaticCommitDisposition::Unavailable;
  }
  if (mode != core::CommitRuntimeMode::Normal) return AutomaticCommitDisposition::Unavailable;
  return AutomaticCommitDisposition::CheckDurability;
}

}  // namespace uwf::app
