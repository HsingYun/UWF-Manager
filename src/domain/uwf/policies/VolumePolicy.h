// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "domain/uwf/model/UwfModel.h"

namespace uwf::core {
// Canonical spelling for a published volume identity; does not resolve mounts.
[[nodiscard]] std::string volumeIdentity(std::string_view volume);
// Normalized current physical mount drive letter observed with this snapshot
// (or empty when unmounted/unknown). Saved DriveLetter is provider metadata,
// not evidence of a current mount; management lookups use the volume GUID.
[[nodiscard]] std::string volumeMountDriveLetter(const VolumeRecord& volume);
[[nodiscard]] const VolumeRecord* findVolumeConfiguration(const SessionSnapshot& session, const VolumeInfo& physical);
// A GUID names a stored configuration. A letter uses its published physical
// address, matching the native CLI's mount-to-GUID resolution without querying.
[[nodiscard]] const VolumeRecord* findVolumeConfiguration(std::span<const VolumeRecord> volumes, std::string_view target);
[[nodiscard]] inline const VolumeRecord* findVolumeConfiguration(const SessionSnapshot& session, std::string_view target) {
  return findVolumeConfiguration(session.volumes, target);
}
// Returns known protection state (true/false) for a volume in a published
// SessionSnapshot, or std::nullopt when the session inventory is partial and
// the target volume was neither enumerated nor confirmed absent.
[[nodiscard]] std::optional<bool> sessionVolumeProtection(const SessionSnapshot& session, const VolumeInfo& physical);
[[nodiscard]] std::optional<bool> sessionVolumeProtection(const SessionSnapshot& session, std::string_view target,
                                                          std::span<const VolumeInfo> physicalVolumes = {});
[[nodiscard]] std::string volumeConfigurationTarget(const VolumeRecord* next, const VolumeInfo& physical);
}  // namespace uwf::core
