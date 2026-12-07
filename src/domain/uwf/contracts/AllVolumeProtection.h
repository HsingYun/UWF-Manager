// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <variant>

#include "domain/uwf/contracts/Types.h"

namespace uwf::compat {
struct AllVolumeProtectionEntry {
  std::string volume;
  // Known missing Next registration is false. Other getter failures remain
  // unknown, with their original failure; they must never become absence.
  std::optional<bool> nextProtected;
  std::optional<Failure> failure;
  bool operator==(const AllVolumeProtectionEntry&) const = default;
};

struct AllVolumeProtectionObservation {
  // Confirmed scope holds the per-volume entries; unconfirmed scope holds the reason.
  std::variant<std::vector<AllVolumeProtectionEntry>, Failure> scope =
      Failure{ErrorKind::Unavailable, Effect::None, "The global complete volume protection scope is unavailable", {}};
  std::optional<bool> value;
  std::optional<Failure> failure;
  [[nodiscard]] bool hasConfirmedScope() const noexcept { return std::holds_alternative<std::vector<AllVolumeProtectionEntry>>(scope); }
  [[nodiscard]] const std::vector<AllVolumeProtectionEntry>* confirmedVolumes() const noexcept {
    return std::get_if<std::vector<AllVolumeProtectionEntry>>(&scope);
  }
  bool operator==(const AllVolumeProtectionObservation&) const = default;
};

struct AllVolumeProtectionItemResult {
  std::string volume;
  std::optional<bool> before;
  // Value established by the existing snapshot or a successful write receipt.
  std::optional<bool> confirmedProtection;
  std::optional<Failure> failure;
  Effect effect = Effect::None;
  std::vector<Attempt> attempts;
  bool operator==(const AllVolumeProtectionItemResult&) const = default;
};

struct AllVolumeProtectionResult {
  std::vector<AllVolumeProtectionItemResult> items;
  // Batch-level abort failure (e.g. mid-batch cancellation or authorization loss)
  // distinct from per-volume item failures.
  std::optional<Failure> batchFailure;
  bool operator==(const AllVolumeProtectionResult&) const = default;
};
}  // namespace uwf::compat
