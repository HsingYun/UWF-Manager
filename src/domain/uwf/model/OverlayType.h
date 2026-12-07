// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <optional>

namespace uwf::core {
enum class OverlayType : int {
  Unknown = -1,  // Unavailable or unrecognized observation.
  RAM = 0,
  Disk = 1,
};
[[nodiscard]] constexpr OverlayType overlayTypeFromValue(const std::int64_t value) {
  return value == static_cast<std::int64_t>(OverlayType::RAM)    ? OverlayType::RAM
         : value == static_cast<std::int64_t>(OverlayType::Disk) ? OverlayType::Disk
                                                                 : OverlayType::Unknown;
}
[[nodiscard]] constexpr OverlayType overlayTypeFromValue(const std::optional<std::int64_t> value) {
  return value ? overlayTypeFromValue(*value) : OverlayType::Unknown;
}
}  // namespace uwf::core
