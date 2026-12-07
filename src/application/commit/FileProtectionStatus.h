// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <optional>
#include <span>

#include "application/overlay/contracts/OverlayPolicy.h"
#include "domain/uwf/model/UwfModel.h"

namespace uwf::app {

enum class FileLocationProtection {
  NotProtected,
  CommitAvailable,
  CommitUnavailable,
};

[[nodiscard]] FileLocationProtection fileLocationProtection(const core::UwfSnapshot& snapshot, const OverlayPolicySnapshot& overlayPolicy,
                                                            std::span<const core::VolumeInfo> physicalVolumes, const QString& path,
                                                            const std::optional<QString>& finalVolumePath = {});

}  // namespace uwf::app
