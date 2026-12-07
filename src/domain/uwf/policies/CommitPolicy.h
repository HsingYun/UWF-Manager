// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "domain/uwf/model/OverlayFlags.h"
#include "domain/uwf/model/OverlayType.h"
#include "domain/uwf/model/TargetValidation.h"

namespace uwf::core {
// UWF file maintenance copies the complete drive-prefixed path into a fixed
// UTF-16 buffer including the trailing NUL (kFileMaintenanceBufferUnits).
[[nodiscard]] constexpr bool fitsFileCommitPathBuffer(const std::size_t completeUtf16Units) { return completeUtf16Units < kFileMaintenanceBufferUnits; }

enum class IndividualCommitRestriction { None, HormActive, ReadOnlyMediaActive, PersistentViewUnavailable };
// Runtime commit mode shared across configuration persistence, file protection
// status, automatic staging, and commit admission:
// - Normal: HORM off, FullCommit off, and ROM confirmed off (exclusions bypass writes).
// - OverlayFlagsUnsupported: HORM off and FullCommit confirmed off, but the active
//   transport exposes no OverlayFlags (e.g. WMI-only hosts). Manual unexcluded commits
//   may be attempted (the driver enforces ROM at dispatch), while exclusions cannot be
//   trusted to bypass writes or certify durability.
enum class CommitRuntimeMode { Normal, OverlayFlagsUnsupported, HormActive, FullCommitActive, ReadOnlyMediaActive, Unknown };
struct IndividualCommitState {
  std::optional<bool> hormEnabled{};
  ObservedOverlayFlags overlayFlags{};
  std::optional<std::uint32_t> romDisposition{};
  std::optional<bool> fullCommit{};
  // Observed Current overlay type (never Next). When Current is confirmed Disk,
  // ROM cannot be active because driver startup forces RAM whenever ROM is set.
  OverlayType currentOverlayType = OverlayType::Unknown;
  [[nodiscard]] constexpr bool fullCommitActive() const {
    return fullCommit == true || (romDisposition && (*romDisposition & RomDispositionFlags::FullCommit) != 0);
  }
  [[nodiscard]] constexpr std::optional<bool> fullCommitState() const {
    if (fullCommitActive()) return true;
    if (fullCommit == false || romDisposition.has_value()) return false;
    return std::nullopt;
  }
  [[nodiscard]] constexpr bool hormTransitionPending() const {
    return hormEnabled == false && romDisposition && (*romDisposition & RomDispositionFlags::Horm) != 0;
  }
};
// Read-Only Media mode remains active under FullCommit; filter-change and
// HORM transition dispositions suppress ROM only when neither FullCommit nor
// HORM is active. FullCommit never creates a persistent view. When OverlayFlags
// has no observed ROM bit, a confirmed Current Disk overlay also proves ROM off.
[[nodiscard]] constexpr std::optional<bool> effectiveReadOnlyMedia(const IndividualCommitState& state) {
  if (state.hormEnabled == true) return true;
  const bool romSuppressed =
      !state.fullCommitActive() && state.romDisposition && (*state.romDisposition & (RomDispositionFlags::FilterChange | RomDispositionFlags::Horm)) != 0;
  if (romSuppressed) return state.hormEnabled == false ? std::optional{false} : std::nullopt;
  const auto readOnlyMedia = state.overlayFlags.hasBit(OverlayFlags::ReadOnlyMedia);
  if (!readOnlyMedia) {
    if (!state.fullCommitActive() && state.currentOverlayType == OverlayType::Disk) return state.hormEnabled == false ? std::optional{false} : std::nullopt;
    return {};
  }
  if (!*readOnlyMedia) return state.hormEnabled == false ? std::optional{false} : std::nullopt;
  if (state.fullCommitActive()) return true;
  if (!state.romDisposition) return {};
  return true;
}
// Authoritative runtime mode classifier shared across configuration persistence,
// file protection status, automatic staging, and commit admission. When the
// active transport proves OverlayFlags has no entry point (e.g. WMI-only hosts),
// HORM is confirmed disabled, and FullCommit is confirmed inactive (via OverlayCommit
// or control-device romDisposition), return OverlayFlagsUnsupported rather than Normal
// unless FilterChange/HORM disposition already proves ROM suppressed; callers then
// distinguish "may attempt explicit commit" from "confirmed non-ROM".
// Transient read failures and dual-missing FullCommit/romDisposition stay Unknown.
[[nodiscard]] constexpr CommitRuntimeMode evaluateCommitRuntimeMode(const IndividualCommitState& state) {
  if (state.hormEnabled == true) return CommitRuntimeMode::HormActive;
  if (state.fullCommitActive()) return state.hormEnabled == false ? CommitRuntimeMode::FullCommitActive : CommitRuntimeMode::Unknown;
  const auto rom = effectiveReadOnlyMedia(state);
  if (rom == true) return CommitRuntimeMode::ReadOnlyMediaActive;
  if (state.hormEnabled != false) return CommitRuntimeMode::Unknown;
  if (rom == false) return CommitRuntimeMode::Normal;
  if (state.overlayFlags.isUnsupported()) return state.fullCommitState() == false ? CommitRuntimeMode::OverlayFlagsUnsupported : CommitRuntimeMode::Unknown;
  return CommitRuntimeMode::Unknown;
}
[[nodiscard]] constexpr bool allowsExplicitCommit(const CommitRuntimeMode mode) noexcept {
  return mode == CommitRuntimeMode::Normal || mode == CommitRuntimeMode::OverlayFlagsUnsupported;
}
[[nodiscard]] constexpr bool allowsRegistryDeletion(const CommitRuntimeMode mode) noexcept {
  return allowsExplicitCommit(mode) || mode == CommitRuntimeMode::FullCommitActive;
}
[[nodiscard]] constexpr bool exclusionsBypassWrites(const CommitRuntimeMode mode) noexcept { return mode == CommitRuntimeMode::Normal; }
// A restriction is returned only from known facts. Preparation can require
// complete state; execution retains the provider's own final capability checks.
[[nodiscard]] constexpr IndividualCommitRestriction individualCommitRestriction(bool currentFilterEnabled, bool targetProtected,
                                                                                const IndividualCommitState& state,
                                                                                std::optional<bool> persistentFileViewReady = {}) {
  if (!currentFilterEnabled || !targetProtected) return IndividualCommitRestriction::None;
  if (state.hormEnabled == true) return IndividualCommitRestriction::HormActive;
  if (effectiveReadOnlyMedia(state) == true) return IndividualCommitRestriction::ReadOnlyMediaActive;
  if (persistentFileViewReady == false) return IndividualCommitRestriction::PersistentViewUnavailable;
  return IndividualCommitRestriction::None;
}
}  // namespace uwf::core
