// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <stop_token>
#include <string>

#include "domain/uwf/policies/VolumePolicy.h"
#include "infrastructure/windows/resources/UniqueHandle.h"

namespace uwf::windows {
// UWF's read-only media/bus observations back inventory admission and the
// execution-time recheck. Failures throw compat::Error; callers decide whether
// to publish Unknown for one inventory item or reject the requested operation.
// When openedDevice is provided and the volume is eligible fixed media, the
// opened handle is returned so callers can issue follow-up volume IOCTLs
// without opening the device twice.
[[nodiscard]] core::PhysicalVolumeFacts readPhysicalVolumeFacts(const std::string& volume, std::stop_token stop = {}, UniqueHandle* openedDevice = nullptr);
}  // namespace uwf::windows
