// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "domain/uwf/model/Observed.h"

namespace uwf::core {
// Single-field configuration intents. The same bits in a runtime disposition
// have different meanings.
enum class OverlayOption { Passthrough, Persistent, ReadOnlyMedia, Count };

struct OverlayFlags {
  static constexpr std::uint32_t Passthrough = 0x1;
  static constexpr std::uint32_t Persistent = 0x2;
  static constexpr std::uint32_t ReadOnlyMedia = 0x4;
  std::uint32_t raw = 0;
  [[nodiscard]] bool passthrough() const { return (raw & Passthrough) != 0; }
  [[nodiscard]] bool persistent() const { return (raw & Persistent) != 0; }
  [[nodiscard]] bool readOnlyMedia() const { return (raw & ReadOnlyMedia) != 0; }
  bool operator==(const OverlayFlags&) const = default;
};

// Observation of OverlayFlags at a policy boundary: an observed bitmask,
// proven unsupported by the active transport, or unknown (unobserved/failed).
class ObservedOverlayFlags final {
 public:
  constexpr ObservedOverlayFlags() = default;

  [[nodiscard]] static constexpr ObservedOverlayFlags unknown() noexcept { return {}; }
  [[nodiscard]] static constexpr ObservedOverlayFlags unsupported() noexcept { return ObservedOverlayFlags{Storage::unsupported()}; }
  [[nodiscard]] static constexpr ObservedOverlayFlags observed(const std::uint32_t value) noexcept { return ObservedOverlayFlags{Storage::observed(value)}; }

  [[nodiscard]] constexpr bool isUnknown() const noexcept { return m_state.isUnknown(); }
  [[nodiscard]] constexpr bool hasValue() const noexcept { return m_state.hasValue(); }
  [[nodiscard]] constexpr bool isUnsupported() const noexcept { return m_state.isUnsupported(); }
  [[nodiscard]] constexpr std::optional<std::uint32_t> observedValue() const noexcept { return m_state.observedValue(); }
  [[nodiscard]] constexpr std::optional<bool> hasBit(const std::uint32_t mask) const noexcept {
    if (const auto* raw = m_state.valuePtr()) return (*raw & mask) != 0;
    return std::nullopt;
  }

  [[nodiscard]] constexpr bool operator==(const ObservedOverlayFlags&) const = default;

 private:
  using Storage = Observed<std::uint32_t>;
  constexpr explicit ObservedOverlayFlags(Storage state) noexcept : m_state(std::move(state)) {}
  Storage m_state;
};

// Runtime control-device disposition bits, separate from configuration OverlayFlags.
struct RomDispositionFlags {
  static constexpr std::uint32_t FilterChange = 0x1;
  static constexpr std::uint32_t Horm = 0x2;
  static constexpr std::uint32_t FullCommit = 0x4;
};

inline constexpr std::size_t kFileMaintenanceBufferUnits = 260;

[[nodiscard]] constexpr std::uint32_t overlayOptionMask(const OverlayOption option) {
  switch (option) {
    case OverlayOption::Passthrough:
      return OverlayFlags::Passthrough;
    case OverlayOption::Persistent:
      return OverlayFlags::Persistent;
    case OverlayOption::ReadOnlyMedia:
      return OverlayFlags::ReadOnlyMedia;
    case OverlayOption::Count:
      break;
  }
  return 0;
}
}  // namespace uwf::core
