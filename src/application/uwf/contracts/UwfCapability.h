// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

namespace uwf::app {

// Host UWF availability resolved from the single authoritative UWF state port.
enum class UwfCapability {
  Available,
  Unavailable,
};

}  // namespace uwf::app
