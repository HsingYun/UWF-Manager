// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <string>

namespace uwf::app {

struct VolumeExclusionContext {
  QString driveLetter{};
  QString systemDrive{};
  std::string volumeId{};
  std::string systemVolumeId{};
};

[[nodiscard]] QString fileExclusionRejectionReason(const QString& rawPath, const VolumeExclusionContext& context = {});

// Validate the supplied spelling without cleaning literal registry key names.
// Picker selections and imported configuration patterns keep their names.
[[nodiscard]] QString registryExclusionRejectionReason(const QString& rawKey);

}  // namespace uwf::app
