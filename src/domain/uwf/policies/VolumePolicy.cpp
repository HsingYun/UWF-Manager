// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "domain/uwf/policies/VolumePolicy.h"

#include <stdexcept>

#include "domain/uwf/model/VolumeIdentity.h"
#include "foundation/paths/DriveLetter.h"

namespace uwf::core {
std::string volumeIdentity(const std::string_view volume) { return normalizeVolumeId(std::string(volume)); }
namespace {
bool sameIdentity(const std::string& first, const std::string& second) {
  return !first.empty() && !second.empty() && volumeIdentity(first) == volumeIdentity(second);
}
template <class Match>
const VolumeRecord* select(std::span<const VolumeRecord> volumes, Match&& match) {
  const VolumeRecord* selected = nullptr;
  for (const auto& record : volumes) {
    if (!match(record)) continue;
    if (selected) throw std::runtime_error("Multiple UWF configurations apply to the selected volume");
    selected = &record;
  }
  return selected;
}
}  // namespace
std::string volumeMountDriveLetter(const VolumeRecord& volume) { return drive::normalize(volume.physicalDriveLetter.value_or(std::string{})); }
const VolumeRecord* findVolumeConfiguration(const SessionSnapshot& session, const VolumeInfo& physical) {
  return select(session.volumes, [&](const auto& record) {
    if (!record.volumeName.empty() && !physical.volumeName.empty()) return sameIdentity(record.volumeName, physical.volumeName);
    const auto address = volumeMountDriveLetter(record);
    return !address.empty() && address == drive::normalize(physical.driveLetter);
  });
}
const VolumeRecord* findVolumeConfiguration(std::span<const VolumeRecord> volumes, const std::string_view target) {
  if (const auto id = parseVolumeId(std::string(target))) return select(volumes, [&](const auto& record) { return parseVolumeId(record.volumeName) == id; });
  const auto address = drive::normalize(std::string(target));
  if (address.empty()) return nullptr;
  return select(volumes, [&](const auto& record) { return volumeMountDriveLetter(record) == address; });
}
std::optional<bool> sessionVolumeProtection(const SessionSnapshot& session, const VolumeInfo& physical) {
  if (const auto* record = findVolumeConfiguration(session, physical)) return record->isProtected;
  if (session.volumeInventoryComplete) return false;
  if (const auto id = parseVolumeId(physical.volumeName); id && session.confirmedAbsentVolumes.contains(*id)) return false;
  return std::nullopt;
}
std::optional<bool> sessionVolumeProtection(const SessionSnapshot& session, const std::string_view target, const std::span<const VolumeInfo> physicalVolumes) {
  if (const auto* record = findVolumeConfiguration(session, target)) return record->isProtected;
  if (session.volumeInventoryComplete) return false;
  if (const auto id = parseVolumeId(std::string(target))) return session.confirmedAbsentVolumes.contains(*id) ? std::optional{false} : std::nullopt;
  if (const auto address = drive::normalize(std::string(target)); !address.empty()) {
    for (const auto& physical : physicalVolumes) {
      if (drive::normalize(physical.driveLetter) != address) continue;
      if (const auto id = parseVolumeId(physical.volumeName); id && session.confirmedAbsentVolumes.contains(*id)) return false;
    }
  }
  return std::nullopt;
}
std::string volumeConfigurationTarget(const VolumeRecord* next, const VolumeInfo& physical) {
  if (next)
    if (const auto id = parseVolumeId(next->volumeName)) return *id;
  if (!physical.driveLetter.empty()) return drive::normalize(physical.driveLetter);
  return parseVolumeId(physical.volumeName).value_or(std::string{});
}
}  // namespace uwf::core
