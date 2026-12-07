// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <stop_token>

#include "application/diagnostics/contracts/SystemInformation.h"

namespace uwf::windows {

[[nodiscard]] app::SystemHardwareInfo systemHardwareInfo(std::stop_token stop = {});
[[nodiscard]] uint32_t systemTotalRamMb();

}  // namespace uwf::windows
