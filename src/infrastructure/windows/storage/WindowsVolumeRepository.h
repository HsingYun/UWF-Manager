// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <memory>

#include "application/volumes/contracts/VolumeRepository.h"
#include "infrastructure/windows/management/wmi/WmiOperations.h"

namespace uwf::windows {
using VolumeInventoryReader = std::function<std::vector<core::VolumeInfo>(std::stop_token)>;
using PhysicalVolumeReader = std::function<core::PhysicalVolumeFacts(const std::string&, std::stop_token)>;
// Explicit transports stay isolated unless a fallback is supplied.
[[nodiscard]] std::shared_ptr<app::VolumeRepository> windowsVolumeRepository(wmi::WmiOperations& inventory, VolumeInventoryReader fallback = {},
                                                                             PhysicalVolumeReader physical = {});
[[nodiscard]] std::shared_ptr<app::VolumeRepository> systemVolumeRepository();
}  // namespace uwf::windows
