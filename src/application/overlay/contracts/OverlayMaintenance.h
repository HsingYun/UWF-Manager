// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <QStringList>
#include <cstdint>
#include <exception>
#include <functional>
#include <optional>
#include <stop_token>
#include <utility>
#include <vector>

#include "application/operations/contracts/OperationError.h"
#include "application/overlay/contracts/MaintenanceValidation.h"
#include "application/overlay/contracts/OverlayPolicy.h"
#include "domain/uwf/contracts/Types.h"
#include "domain/uwf/policies/CommitPolicy.h"

namespace uwf::app {
[[nodiscard]] inline bool sameVolumeId(const QString& left, const QString& right) {
  const auto parsedLeft = compat::parseVolumeId(left.toStdString());
  const auto parsedRight = compat::parseVolumeId(right.toStdString());
  if (parsedLeft && parsedRight) return *parsedLeft == *parsedRight;
  return left == right;
}
// Explicit draft intents. Configuration phases order complete-volume protection
// before its per-volume exceptions. Storage participates in the overlay
// transition plan; remaining runtime maintenance follows configuration writes.
struct OverlayMaintenanceChanges {
  std::optional<QString> storageVolume{};
  std::optional<bool> hormEnabled{};
  bool fullCommit = false;
  std::optional<bool> allVolumesProtected{};
  [[nodiscard]] bool empty() const { return !storageVolume && !hormEnabled && !fullCommit && !allVolumesProtected; }
  [[nodiscard]] bool onlyDisablesHorm() const { return hormEnabled == false && !storageVolume && !fullCommit && !allVolumesProtected; }
  [[nodiscard]] std::size_t count() const {
    return static_cast<std::size_t>(storageVolume.has_value()) + static_cast<std::size_t>(hormEnabled.has_value()) + static_cast<std::size_t>(fullCommit) +
           static_cast<std::size_t>(allVolumesProtected.has_value());
  }
  bool operator==(const OverlayMaintenanceChanges&) const = default;
};
enum class OverlayMaintenanceSupport { Unknown, Supported, Unsupported, Unavailable };
struct OverlayMaintenanceCapability {
  OverlayMaintenanceSupport support = OverlayMaintenanceSupport::Unknown;
  QString reason;
  [[nodiscard]] bool canAttempt() const { return support == OverlayMaintenanceSupport::Supported || support == OverlayMaintenanceSupport::Unknown; }
};
struct OverlaySwapVolume {
  QString id;
  QString driveLetter;
  QString label;
  std::optional<std::uint64_t> freeBytes{};
  bool eligible = true;
  std::optional<std::uint32_t> currentMarker;
  std::optional<std::uint32_t> nextMarker;
};
enum class OverlayStorageOrigin { Unknown, ConfiguredMarker, SystemDriveDefault, NotUsed };
enum class OverlayStorageIssue { None, ObservationUnavailable, OverlayTypeUnknown, MarkerUnavailable, MultipleHosts, SystemDriveUnavailable };
// A configuration-derived location, never proof that a physical swapfile was
// created, opened, or migrated. A candidate in the picker is not an observation.
struct OverlayStorageLocation {
  OverlayStorageOrigin origin = OverlayStorageOrigin::Unknown;
  std::optional<QString> volumeId;
  QString driveLetter;
  QString diagnostics;
  OverlayStorageIssue issue = OverlayStorageIssue::None;
};
struct OverlayHormBlockedVolume {
  QString volumeId;
  QString name;
  bool operator==(const OverlayHormBlockedVolume&) const = default;
};
struct OverlayHormVolumeProtection {
  bool allProtected = false;
  std::vector<OverlayHormBlockedVolume> blockedVolumes{};
  QString detailError{};
};
template <typename OnCancel, typename ReadMountedPaths>
[[nodiscard]] inline std::vector<OverlayHormBlockedVolume> resolveBlockedHormVolumes(const std::vector<std::string>& volumeIds, const OnCancel& checkCancel,
                                                                                     const ReadMountedPaths& readMountedPaths, QString& detailError) {
  std::vector<OverlayHormBlockedVolume> blocked;
  blocked.reserve(volumeIds.size());
  for (const auto& id : volumeIds) {
    checkCancel();
    QStringList names;
    try {
      for (const auto& path : readMountedPaths(compat::volumePath(id))) names.append(QString::fromStdString(path));
    } catch (const std::exception& error) {
      if (!detailError.isEmpty()) detailError += QLatin1Char('\n');
      detailError += QString::fromStdString(id) + QStringLiteral(": ") + QString::fromUtf8(error.what());
    }
    blocked.push_back({QString::fromStdString(compat::normalizeVolumeId(id)), names.join(QStringLiteral(", "))});
  }
  return blocked;
}
enum class HibernationFileType { Unknown, None, Reduced, Full };
struct OverlayHibernationCapabilities {
  bool systemS4 = false;
  bool hiberFilePresent = false;
  HibernationFileType fileType = HibernationFileType::Unknown;
  [[nodiscard]] bool available() const { return systemS4 && hiberFilePresent && fileType == HibernationFileType::Full; }
};
// Explicit read-only host facts. Missing functions leave the corresponding
// observation unknown; an application adapter never resolves Windows services.
struct OverlayMaintenanceReadOnlyPorts {
  std::function<OverlayHormVolumeProtection(std::stop_token)> hormVolumeProtection{};
  std::function<OverlayHibernationCapabilities(std::stop_token)> hibernationCapabilities{};
};
struct OverlayMaintenanceCapabilities {
  OverlayMaintenanceCapability fullCommit{};
  OverlayMaintenanceCapability swap{};
  OverlayMaintenanceCapability horm{};
  OverlayMaintenanceCapability protectAll{};
  OverlayMaintenanceCapability unprotectAll{};
};
struct OverlayStorageObservation {
  std::optional<std::uint32_t> maximumOverlaySize{};
  std::optional<std::vector<OverlaySwapVolume>> volumes{};
  OverlayStorageLocation current{};
  OverlayStorageLocation next{};
  QString systemDrive{};
  std::optional<QString> systemVolumeId{};
  QString systemDriveError{};
};
struct OverlayHormPrerequisites {
  std::optional<bool> hibernationAvailable{};
  std::optional<OverlayHibernationCapabilities> hibernationCapabilities{};
  QString hibernationError{};
  std::optional<bool> allVolumesProtected{};
  std::vector<OverlayHormBlockedVolume> blockedVolumes{};
  QString allVolumesProtectedError{};
};
struct OverlayBulkProtectionScope {
  std::optional<bool> satisfied{};
  // Complete registered Next identities from published UWF state.
  // The ordinary settings snapshot may filter stale drive-letter aliases.
  std::optional<std::vector<QString>> targetVolumes{};
};
struct OverlayBulkProtectionState {
  OverlayBulkProtectionScope protectAll{};
  OverlayBulkProtectionScope unprotectAll{};
};
// Missing observations stay unknown. Host markers are not byte/MB sizes.
struct OverlayMaintenanceDetails {
  [[nodiscard]] core::IndividualCommitState runtimeState() const { return runtime; }
  std::optional<bool> systemVolumeProtected{};
  core::IndividualCommitState runtime{};
  OverlayMaintenanceCapabilities capabilities{};
  OverlayStorageObservation storage{};
  OverlayHormPrerequisites horm{};
  OverlayBulkProtectionState bulkProtection{};
  QString readError{};
};
struct OverlayMaintenanceSnapshot : OverlayMaintenanceDetails {
  OverlayPolicySnapshot policy{};
};
// Single source of truth for checking whether a Disk storage host target is
// uniquely configured in an observed maintenance snapshot.
[[nodiscard]] inline bool storageTargetSatisfied(const OverlayMaintenanceSnapshot& observed, const QString& volume) {
  if (!observed.storage.volumes || core::overlayTypeFromValue(observed.policy.next.overlayType.observedValue()) != core::OverlayType::Disk) return false;
  bool selected = false;
  for (const auto& item : *observed.storage.volumes) {
    if (sameVolumeId(item.id, volume)) {
      if (!item.nextMarker || *item.nextMarker == 0) return false;
      selected = true;
    } else if (item.nextMarker && *item.nextMarker != 0) {
      return false;
    }
  }
  return selected;
}
struct AllVolumeProtectionItemResult {
  QString volumeId;
  // Value established by the existing snapshot or a successful write receipt.
  std::optional<bool> confirmedProtection{};
  QString error{};
  std::optional<OperationFailure> failure{};
  WriteEffect effect = WriteEffect::None;
};
struct OverlayMaintenanceFailure {
  OperationFailure operation{};
  std::optional<MaintenanceValidationIssue> validationIssue{};
  QString detail{};
};
struct OverlayMaintenanceResult {
  OverlayMaintenanceSnapshot snapshot{};
  std::optional<OverlayMaintenanceFailure> failure{};
  WriteEffect effect = WriteEffect::None;
  std::vector<AllVolumeProtectionItemResult> allVolumeItems{};
  [[nodiscard]] static OverlayMaintenanceResult confirmed(OverlayMaintenanceSnapshot observed, WriteEffect writeEffect = WriteEffect::Confirmed,
                                                          std::vector<AllVolumeProtectionItemResult> items = {}) {
    return {std::move(observed), std::nullopt, writeEffect, std::move(items)};
  }
  [[nodiscard]] static OverlayMaintenanceResult unconfirmed(OverlayMaintenanceSnapshot observed, WriteEffect writeEffect = WriteEffect::None,
                                                            std::vector<AllVolumeProtectionItemResult> items = {}) {
    return {std::move(observed),
            OverlayMaintenanceFailure{OperationFailure{OperationFailureKind::Failed, writeEffect, {}}, MaintenancePlanIssue::ResultUnconfirmed, {}},
            writeEffect, std::move(items)};
  }
  [[nodiscard]] static OverlayMaintenanceResult failed(OverlayMaintenanceSnapshot observed, OverlayMaintenanceFailure info,
                                                       std::vector<AllVolumeProtectionItemResult> items = {}) {
    const auto writeEffect = info.operation.effect;
    return {std::move(observed), std::move(info), writeEffect, std::move(items)};
  }
  [[nodiscard]] bool succeeded() const { return !failure; }
};
class OverlayMaintenanceActions {
 public:
  virtual ~OverlayMaintenanceActions() = default;
  [[nodiscard]] virtual OverlayMaintenanceSnapshot observe(std::stop_token stop = {}) = 0;
  // Project shared in-memory observations without refreshing the host or UWF.
  [[nodiscard]] virtual std::optional<OverlayMaintenanceSnapshot> snapshot() const { return {}; }
  [[nodiscard]] virtual OverlayMaintenanceResult fullCommit(std::stop_token stop = {}) = 0;
  [[nodiscard]] virtual OverlayMaintenanceResult createSwap(const QString& volume, std::stop_token stop = {}) = 0;
  [[nodiscard]] virtual OverlayMaintenanceResult setHorm(bool enabled, std::stop_token stop = {}) = 0;
  [[nodiscard]] virtual OverlayMaintenanceResult setAllVolumesProtected(bool enabled, std::stop_token stop = {}) {
    (void)enabled;
    (void)stop;
    return OverlayMaintenanceResult::failed(
        {}, {OperationFailure{OperationFailureKind::Unsupported, WriteEffect::None, {}}, MaintenancePlanIssue::BatchProtectionUnsupported, {}});
  }
};
}  // namespace uwf::app
