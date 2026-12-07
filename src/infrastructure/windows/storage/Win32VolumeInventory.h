// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <Windows.h>

#include <stop_token>

#include "domain/uwf/model/UwfModel.h"

namespace uwf::windows {
struct Win32VolumeQueries {
  decltype(&GetLogicalDrives) logicalDrives = GetLogicalDrives;
  decltype(&GetDriveTypeW) driveType = GetDriveTypeW;
  decltype(&GetVolumeInformationW) information = GetVolumeInformationW;
  decltype(&GetDiskFreeSpaceExW) capacity = GetDiskFreeSpaceExW;
  decltype(&GetVolumeNameForVolumeMountPointW) volumeName = GetVolumeNameForVolumeMountPointW;
};

[[nodiscard]] std::vector<core::VolumeInfo> readWin32Inventory(const Win32VolumeQueries& queries = {}, std::stop_token stop = {});
}  // namespace uwf::windows
