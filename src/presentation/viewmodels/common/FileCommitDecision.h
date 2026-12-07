// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <optional>
#include <string>
#include <vector>

#include "application/commit/contracts/CommitPlan.h"
#include "application/paths/ExclusionCoverage.h"
#include "application/paths/PathPolicy.h"
#include "foundation/paths/DriveLetter.h"
#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {

struct VolumeFileCommitState {
  bool allowed = false;
  QString restriction{};
  std::vector<std::string> fileExclusions{};
  QString driveLetter{};
  bool operator==(const VolumeFileCommitState&) const = default;
};

struct VolumeFileCommitDecision {
  bool allowed = false;
  QString targetPath{};
  std::optional<app::FileCommitTarget> fileTarget{};
  QString restriction{};
  bool operator==(const VolumeFileCommitDecision&) const = default;
};

[[nodiscard]] inline VolumeFileCommitDecision evaluateVolumeFileCommit(const VolumeFileCommitState& volume, const app::paths::VolumeFilePath& target) {
  if (!volume.allowed) {
    return {false, {}, {}, volume.restriction.isEmpty() ? PresentationText::tr("UWF is currently unavailable") : volume.restriction};
  }
  if (const auto exclusion = app::rawFileCommitSkipExclusion(volume.fileExclusions, target.relativePath); !exclusion.isEmpty()) {
    return {
        false, {}, {}, PresentationText::tr("This path is covered by a current-session file exclusion and cannot be committed.\nExclusion: %1").arg(exclusion)};
  }
  const auto drive = QString::fromStdString(drive::normalize(volume.driveLetter.toStdString()));
  const QString displayPath = !drive.isEmpty() ? (drive + target.relativePath) : app::paths::volumeFilePath(target);
  return {true, displayPath, app::FileCommitTarget{target.volume, target.relativePath}, {}};
}

}  // namespace uwf::presentation
