// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "domain/uwf/contracts/Backend.h"
#include "domain/uwf/contracts/VolumeProtectionInventory.h"

namespace uwf::windows {
// Enumerate eligible physical volumes and include the system partition's stable GUID.
[[nodiscard]] compat::VolumeProtectionInventory readVolumeProtectionInventory(bool currentFilter, const compat::Context& context = {});
}  // namespace uwf::windows
