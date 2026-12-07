// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <optional>
#include <string>
#include <type_traits>

#include "domain/uwf/contracts/UwfStateFacts.h"

namespace uwf::compat {
enum class RuleId {
  InvalidRequest,
  AdministratorRequired,
  HormBlocksConfiguration,
  CurrentFilterMustBeOff,
  FullCommitNeedsCurrentFilter,
  FullCommitDispositionConflict,
  HormEnableNeedsCurrentFilter,
  HormEnableNeedsRam,
  HormEnableNeedsRomFlags,
  HormDisableNeedsRomFlag,
  HormEnableNeedsHiberFile,
  HormEnableNeedsProtectedVolumes,
  HormDispositionConflict,
  ControlDeviceRequired,
  ShutdownPrivilegeRequired,
  FilterDispositionConflict,
  IncompatibleOverlayConfiguration,
  ResetNeedsCurrentFilter,
  ResetNeedsDisk,
  ResetNeedsPersistence,
  InvalidSavedResetMode,
  CapturedDefaultsRequired,
  ExistingNextVolume,
  MissingNextVolume,
  MissingCurrentVolume,
  IneligibleVolume,
  FixedMediaRequired,
  MaintenanceNeedsProtection,
  ExcludedTargetDeletion,
  HormBlocksMaintenance,
  RomBlocksMaintenance,
  PersistentFileViewUnavailable,
  OverlayEnumerationNeedsCurrentFilter,
  OverlayEnumerationNeedsProtection,
  InvalidServicingStatus,
  MissingServicingRestoreState,
  FileTargetTooLong,
  ReservedFileTarget,
  MissingFileTarget,
  FileCommitRequiresDriveLetter,
  InvalidFileTargetKind,
  NonemptyDirectory,
  ServicingStatusRequired,
  InvalidStoredOverlayType,
  RomConfigurationNotPersistent
};
struct Reject {
  RuleId rule;
  ErrorKind kind;
  std::string reason;
  [[nodiscard]] Failure failure() const;
};

[[nodiscard]] Failure writeBlockedByRefreshFailure(const Failure& refreshFailure);
template <class R>
  requires(std::is_same_v<R, SetVolume> || std::is_same_v<R, CreateSwapfile>)
[[nodiscard]] std::optional<AddVolume> requiredVolumeRegistration(const R& request, const std::optional<bool> nextPresence) {
  if (nextPresence != false) return {};
  if constexpr (std::is_same_v<R, SetVolume>) {
    if (request.property != VolumeProperty::Protected || !request.value) return {};
  }
  return AddVolume{request.volume, request.driveLetter};
}

// Shared admission for public requests, including validation of their arguments.
[[nodiscard]] constexpr bool isServicingExit(const bool enabling, const std::uint32_t status) noexcept {
  return !enabling && (status == servicingStatus::started || status == servicingStatus::failed);
}
[[nodiscard]] std::optional<Reject> requestAdmissionFailure(const Request& request, const UwfStateFacts& facts);
[[nodiscard]] std::optional<Reject> offlineConfigurationFailure(const UwfStateFacts& facts);
[[nodiscard]] Reject missingServicingStatus();
}  // namespace uwf::compat
