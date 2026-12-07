// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <initializer_list>

namespace uwf::app {

// Skipping an automatic commit does not prove that data has reached the base
// volume. Explicit commits and list writes retain their own admission.
enum class AutomaticCommitDisposition : std::uint8_t {
  Unavailable = 0,
  CheckDurability = 1,
  AlreadyPersistent = 2,
  SkipReadOnlyMedia = 3,
  SkipRetainedOverlay = 4,
  SkipHormActive = 5,
  SkipHormTransition = 6,
  SkipFullCommit = 7,
};

[[nodiscard]] constexpr bool automaticFileCommitPaused(const AutomaticCommitDisposition disposition) {
  switch (disposition) {
    case AutomaticCommitDisposition::SkipReadOnlyMedia:
    case AutomaticCommitDisposition::SkipRetainedOverlay:
    case AutomaticCommitDisposition::SkipHormActive:
    case AutomaticCommitDisposition::SkipHormTransition:
    case AutomaticCommitDisposition::SkipFullCommit:
      return true;
    default:
      return false;
  }
}

// Shared by preparation, execution and presentation. Pausing an automatic
// action is distinct from certifying that its data is already persistent.
class AutomaticCommitSummary {
 public:
  constexpr AutomaticCommitSummary() = default;
  constexpr AutomaticCommitSummary(const std::initializer_list<AutomaticCommitDisposition> dispositions) {
    for (const auto disposition : dispositions) include(disposition);
  }

  constexpr void include(const AutomaticCommitDisposition disposition) { m_mask = static_cast<std::uint8_t>(m_mask | bit(disposition)); }
  [[nodiscard]] constexpr bool has(const AutomaticCommitDisposition disposition) const { return (m_mask & bit(disposition)) != 0; }
  [[nodiscard]] constexpr bool empty() const { return m_mask == 0; }

  [[nodiscard]] constexpr bool unavailable() const { return has(AutomaticCommitDisposition::Unavailable); }
  [[nodiscard]] constexpr bool commitRequired() const { return has(AutomaticCommitDisposition::CheckDurability); }
  [[nodiscard]] constexpr bool alreadyPersistent() const { return has(AutomaticCommitDisposition::AlreadyPersistent); }
  [[nodiscard]] constexpr bool readOnlyMediaPaused() const { return has(AutomaticCommitDisposition::SkipReadOnlyMedia); }
  [[nodiscard]] constexpr bool retainedOverlayPaused() const { return has(AutomaticCommitDisposition::SkipRetainedOverlay); }
  [[nodiscard]] constexpr bool hormPaused() const { return has(AutomaticCommitDisposition::SkipHormActive); }
  [[nodiscard]] constexpr bool hormTransitionPaused() const { return has(AutomaticCommitDisposition::SkipHormTransition); }
  [[nodiscard]] constexpr bool fullCommitPaused() const { return has(AutomaticCommitDisposition::SkipFullCommit); }

  [[nodiscard]] constexpr bool unsupported() const { return readOnlyMediaPaused() || hormPaused() || fullCommitPaused(); }
  [[nodiscard]] constexpr bool paused() const { return unsupported() || retainedOverlayPaused() || hormTransitionPaused(); }
  [[nodiscard]] constexpr bool partiallyPaused() const { return paused() && commitRequired(); }

  bool operator==(const AutomaticCommitSummary&) const = default;

 private:
  [[nodiscard]] static constexpr std::uint8_t bit(const AutomaticCommitDisposition disposition) {
    return static_cast<std::uint8_t>(1U << static_cast<std::uint8_t>(disposition));
  }
  std::uint8_t m_mask = 0;
};

}  // namespace uwf::app
