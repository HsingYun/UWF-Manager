// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <memory>
#include <optional>
#include <stop_token>
#include <system_error>

#include "application/operations/contracts/OperationError.h"
#include "application/overlay/contracts/OverlayFilesTypes.h"
#include "application/overlay/contracts/OverlayPolicy.h"
#include "application/overlay/contracts/OverlayUsage.h"
#include "application/uwf/contracts/UwfCapability.h"
#include "domain/uwf/contracts/Backend.h"
#include "domain/uwf/model/UwfModel.h"

namespace uwf::app {
class VolumeRepository;
template <class T>
[[nodiscard]] inline const T& requireObservedFact(const std::optional<T>& fact, const char* message) {
  if (!fact) throw OperationError(std::make_error_code(std::errc::state_not_recoverable), message);
  return *fact;
}
[[nodiscard]] OverlayPolicyFailureOrigin overlayPolicyFailureOrigin(compat::ErrorKind kind) noexcept;
// First publication for a client that can proceed without a physical inventory.
void initializeUwfState(const compat::Uwf& system, const VolumeRepository& volumes, const compat::Context& context);
// Resolve live host UWF availability. Uses the authoritative published state
// snapshot when available unless ignorePublished is true, falling back to probing.
[[nodiscard]] UwfCapability resolveUwfCapability(const compat::Uwf& system, bool ignorePublished = false);
[[nodiscard]] core::OverlayType overlayTypeFromUwf(std::uint32_t type);
[[nodiscard]] core::VolumeRecord publishedVolumeRecord(const std::string& id, const compat::VolumeStateFacts& volume,
                                                       std::optional<std::string> physicalDriveLetter = std::nullopt);
[[nodiscard]] std::string toUwfFilePath(const std::string& path, const std::string& driveLetter);
// Project published configuration and an explicitly sampled runtime usage without I/O.
// File exclusions retain their original provider patterns under the owning GUID;
// display addresses are a separate consumer projection.
[[nodiscard]] OverlayPolicySnapshot publishedOverlayPolicy(const compat::UwfStateFacts& state);
[[nodiscard]] core::UwfSnapshot publishedUwfSnapshot(const compat::UwfStateFacts& state, UwfCapability capability, bool elevated, compat::OverlayUsage usage);
void publishUwfPhysicalState(compat::UwfStateFacts& state, const std::vector<core::VolumeInfo>& volumes);
// Refresh configuration and then resolve each session's configured letter using
// the collected inventory. Unresolved identities leave unmatched mounts unknown.
[[nodiscard]] compat::Response refreshUwfStateWithPhysicalInventory(const compat::Uwf& system, const std::vector<core::VolumeInfo>& volumes,
                                                                    const compat::Context& context = {});
// Confirm a single volume omitted from a partial session inventory via exact
// GetVolume + GetFileExclusions, rolling back published state if GetFileExclusions fails.
[[nodiscard]] compat::UwfStateSnapshot confirmSessionVolume(const compat::Uwf& system, std::string volume, compat::Session session, bool requireWritable,
                                                            std::stop_token stop = {});
[[nodiscard]] std::shared_ptr<OverlayUsageReader> uwfOverlayUsageReader(std::shared_ptr<compat::Uwf> system);
[[nodiscard]] QVector<OverlayFileEntry> loadUwfOverlayFiles(const compat::Uwf& system, const QString& volumeGuid, std::stop_token stopToken);
}  // namespace uwf::app
