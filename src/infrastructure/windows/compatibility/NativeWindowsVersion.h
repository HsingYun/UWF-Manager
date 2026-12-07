// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>

namespace uwf::windows {

struct NativeWindowsVersion {
  bool observed = false;
  std::uint32_t major = 0;
  std::uint32_t minor = 0;
  std::uint32_t build = 0;
  std::uint32_t revision = 0;
  bool workstation = true;
};

[[nodiscard]] const NativeWindowsVersion& nativeWindowsVersion();

}  // namespace uwf::windows
