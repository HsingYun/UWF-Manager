// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <optional>

#include "application/overlay/contracts/OverlayPolicyError.h"
#include "domain/uwf/model/Observed.h"
#include "domain/uwf/model/OverlayFlags.h"
#include "domain/uwf/model/UwfModel.h"

namespace uwf::core {
struct ConfigurationModeState;
struct IndividualCommitState;
}  // namespace uwf::core
namespace uwf::app {

enum class PersistentReset { Preserve = 0, Clear = 1, UseSavedMode = 255 };
using core::OverlayFlags;
using core::OverlayOption;

// Domain-typed observation for overlay policy fields: Unobserved, Available(T),
// Unsupported (backend has no entry point), or Failed(OverlayPolicyFailure).
template <typename T>
class PolicyObservation final {
 public:
  constexpr PolicyObservation() = default;

  [[nodiscard]] static constexpr PolicyObservation unobserved() noexcept { return {}; }
  [[nodiscard]] static constexpr PolicyObservation available(T value) { return PolicyObservation{Storage::observed(std::move(value))}; }
  [[nodiscard]] static constexpr PolicyObservation unsupported() noexcept { return PolicyObservation{Storage::unsupported()}; }
  [[nodiscard]] static constexpr PolicyObservation failed(OverlayPolicyFailure detail) { return PolicyObservation{Storage::failed(std::move(detail))}; }

  [[nodiscard]] constexpr bool isUnobserved() const noexcept { return m_state.isUnknown(); }
  [[nodiscard]] constexpr bool isAvailable() const noexcept { return m_state.hasValue(); }
  [[nodiscard]] constexpr bool isUnsupported() const noexcept { return m_state.isUnsupported(); }
  [[nodiscard]] constexpr bool isFailed() const noexcept { return m_state.isFailed(); }

  [[nodiscard]] constexpr const T* valuePtr() const noexcept { return m_state.valuePtr(); }
  [[nodiscard]] constexpr T* valuePtr() noexcept { return m_state.valuePtr(); }
  [[nodiscard]] constexpr std::optional<T> observedValue() const { return m_state.observedValue(); }
  [[nodiscard]] constexpr const OverlayPolicyFailure* failure() const noexcept { return m_state.failure(); }

  constexpr void setValue(std::optional<T> value) {
    if (value)
      m_state.set(std::move(*value));
    else
      m_state.reset();
  }
  constexpr void reset() noexcept { m_state.reset(); }

  [[nodiscard]] constexpr bool operator==(const PolicyObservation&) const = default;

 private:
  using Storage = core::Observed<T, OverlayPolicyFailure>;
  constexpr explicit PolicyObservation(Storage state) : m_state(std::move(state)) {}
  Storage m_state;
};

struct OverlayConfigurationTarget {
  core::OverlayConfig overlay;
  std::optional<OverlayFlags> flags{};
  std::optional<std::int64_t> reset{};
  // Explicit options and bits normalized by this transition are final targets;
  // unrelated provider-observed flags are not written back or overwritten.
  std::uint32_t flagMask = 0;
  // True only for Disk -> RAM without explicit flag edits or swapfile storage:
  // SetOverlayType(RAM) clears Disk-only flags internally, so Unsupported flags
  // remain valid, whereas targeting Disk requires observing Next.OverlayFlags
  // to clear any active Read-Only Media bit beforehand.
  bool allowUnsupportedFlags = false;
};

struct OverlayPolicySession {
  PolicyObservation<bool> filterEnabled;
  // Preserve unknown provider values instead of substituting RAM.
  PolicyObservation<std::int64_t> overlayType;
  PolicyObservation<OverlayFlags> flags;
};

struct OverlayPolicySnapshot {
  bool transportAvailable = false;
  OverlayPolicySession current;
  OverlayPolicySession next;
  PolicyObservation<std::int64_t> resetPersistentState;

  // A second projection fills only missing fields; explicit outcomes and the
  // primary transport's availability keep their original meaning.
  void fillUnobserved(const OverlayPolicySnapshot& other);
  // A complete Current flag observation also establishes the ROM bit. The
  // domain can know that bit even when other flags have not been observed.
  [[nodiscard]] core::IndividualCommitState currentCommitState(core::IndividualCommitState runtime) const;
  // Single policy-merged mode projection combining snapshot facts with this
  // overlay policy observation (authoritative for UI, planning, and staging).
  [[nodiscard]] core::ConfigurationModeState configurationModeState(const core::UwfSnapshot& snapshot) const;
  // Whether Next registry exclusions can be confirmed to bypass writes across
  // restarts (false when Current or Next overlay flags are proven Unsupported).
  [[nodiscard]] bool supportsNextExclusionDurability(const core::UwfSnapshot& snapshot) const noexcept;
  [[nodiscard]] std::optional<PersistentReset> resetMode() const;
  [[nodiscard]] std::optional<bool> currentPersistentDisk() const;
  // Retention across the next restart is distinct from committing to the base
  // volume. Both sessions must retain Disk + Persistent without ROM, the live
  // reset control must say Preserve, and the target must stay protected.
  [[nodiscard]] bool preservesOverlayData() const;
};

struct OverlayPolicyDelta {
  std::optional<bool> passthrough{};
  std::optional<bool> persistent{};
  std::optional<bool> readOnlyMedia{};
  std::optional<PersistentReset> reset{};
  [[nodiscard]] std::uint32_t flagMask() const;
  [[nodiscard]] std::uint32_t applyFlags(std::uint32_t baseline) const;
  [[nodiscard]] bool empty() const;
  bool operator==(const OverlayPolicyDelta&) const = default;
};

}  // namespace uwf::app
