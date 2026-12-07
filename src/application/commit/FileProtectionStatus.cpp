// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/commit/FileProtectionStatus.h"

#include <algorithm>

#include "application/identity/contracts/ObjectIdentity.h"
#include "application/paths/ExclusionCoverage.h"
#include "application/paths/PathPolicy.h"
#include "domain/uwf/model/OverlayFlags.h"
#include "domain/uwf/model/VolumeIdentity.h"
#include "domain/uwf/policies/CommitPolicy.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/text/StringUtil.h"

namespace uwf::app {

FileLocationProtection fileLocationProtection(const core::UwfSnapshot& snapshot, const OverlayPolicySnapshot& overlayPolicy,
                                              const std::span<const core::VolumeInfo> physicalVolumes, const QString& path,
                                              const std::optional<QString>& finalVolumePath) {
  if (!snapshot.uwfAvailable || !snapshot.current.filter.enabled) return FileLocationProtection::NotProtected;
  const auto runtime = overlayPolicy.currentCommitState(core::configurationModeState(snapshot).runtime);
  const auto runtimeMode = core::evaluateCommitRuntimeMode(runtime);
  if (runtimeMode == core::CommitRuntimeMode::FullCommitActive) return FileLocationProtection::NotProtected;
  const auto resolved = finalVolumePath ? paths::splitVolumeFilePath(*finalVolumePath) : std::nullopt;
  const auto effective = resolved ? resolved : paths::splitVolumeFilePath(path);
  if (!effective) return FileLocationProtection::NotProtected;
  const auto& volumeKey = effective->volume;
  const auto& relativePath = effective->relativePath;
  const auto* volume = core::findVolumeConfiguration(snapshot.current, volumeKey);
  if (!volume) {
    return core::sessionVolumeProtection(snapshot.current, volumeKey, physicalVolumes) == false ? FileLocationProtection::NotProtected
                                                                                                : FileLocationProtection::CommitUnavailable;
  }
  if (!volume->isProtected) return FileLocationProtection::NotProtected;
  if (runtimeMode == core::CommitRuntimeMode::HormActive || runtimeMode == core::CommitRuntimeMode::ReadOnlyMediaActive)
    return FileLocationProtection::CommitUnavailable;
  // Read-Only Media overrides file exclusions. When runtime mode is Unknown,
  // only known non-ROM flags allow trusting write-bypassing exclusions.
  const bool exclusionsBypass = core::exclusionsBypassWrites(runtimeMode) ||
                                (runtimeMode == core::CommitRuntimeMode::Unknown && runtime.overlayFlags.hasBit(core::OverlayFlags::ReadOnlyMedia) == false);
  if (runtimeMode == core::CommitRuntimeMode::Unknown && !exclusionsBypass) return FileLocationProtection::CommitUnavailable;
  const auto volumeId = core::parseVolumeId(volume->volumeName);
  const core::VolumeInfo* physical = nullptr;
  if (volumeId) {
    if (const auto it = std::ranges::find_if(physicalVolumes, [&](const core::VolumeInfo& info) { return core::parseVolumeId(info.volumeName) == volumeId; });
        it != physicalVolumes.end())
      physical = &*it;
  } else if (!volume->driveLetter.empty()) {
    if (const auto it =
            std::ranges::find_if(physicalVolumes, [&](const core::VolumeInfo& info) { return equalAsciiInsensitive(info.driveLetter, volume->driveLetter); });
        it != physicalVolumes.end())
      physical = &*it;
  }
  // On file systems outside UWF file-overlay support (such as exFAT/ReFS), neither
  // file exclusions nor per-file commits apply; the volume filter still redirects writes.
  if (physical && !core::supportsFileOverlayOperations(physical->support)) return FileLocationProtection::CommitUnavailable;
  auto found = snapshot.current.fileExclusions.find(volume->volumeName);
  if (found == snapshot.current.fileExclusions.end() && volumeId) found = snapshot.current.fileExclusions.find(*volumeId);
  if (found != snapshot.current.fileExclusions.end()) {
    const auto coverage = rawFileExclusionCoverage(found->second, relativePath);
    if (coverage.writesBypass()) return exclusionsBypass ? FileLocationProtection::NotProtected : FileLocationProtection::CommitUnavailable;
    if (coverage.commitSkipped()) return FileLocationProtection::CommitUnavailable;
  }
  // Match VolumeConfigurationEditor::commitEligibility and RequestAdmissionRules:
  // advise per-file commit when mode permits explicit attempts (Normal or
  // OverlayFlagsUnsupported) and the complete path fits within the management buffer.
  if (!core::allowsExplicitCommit(runtimeMode)) return FileLocationProtection::CommitUnavailable;
  if (volume->driveLetter.empty()) return FileLocationProtection::CommitUnavailable;
  if (!core::fitsFileCommitPathBuffer(static_cast<std::size_t>(volume->driveLetter.size()) + static_cast<std::size_t>(relativePath.size())))
    return FileLocationProtection::CommitUnavailable;
  if (volume->physicalDriveLetter) {
    if (volume->physicalDriveLetter->empty() || !equalAsciiInsensitive(volume->driveLetter, *volume->physicalDriveLetter))
      return FileLocationProtection::CommitUnavailable;
  } else if (physical && (physical->driveLetter.empty() || !equalAsciiInsensitive(volume->driveLetter, physical->driveLetter))) {
    return FileLocationProtection::CommitUnavailable;
  }
  // Committing through a volume mount point or directory junction alias is rejected
  // by UWF commit traversal (ReparsePoint); only advise CommitAvailable when the
  // displayed path addresses the backing volume's direct drive path.
  if (resolved) {
    const auto input = paths::splitVolumeFilePath(paths::normalize(path));
    if (!input || !equalAsciiInsensitive(input->volume, volume->driveLetter) || !equalObjectNames(paths::windowsSeparators(input->relativePath), relativePath))
      return FileLocationProtection::CommitUnavailable;
  }
  return FileLocationProtection::CommitAvailable;
}

}  // namespace uwf::app
