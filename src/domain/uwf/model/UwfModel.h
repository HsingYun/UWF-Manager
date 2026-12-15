// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

// Current is the loaded session; Next takes effect after restart. *Mb fields use UWF MB.

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "domain/uwf/model/OverlayFlags.h"
#include "domain/uwf/model/OverlayType.h"

namespace uwf::core {

struct FilterState {
  bool enabled = false;
};

// Type and capacity are session-scoped; thresholds are global runtime settings.
struct OverlayConfig {
  OverlayType type = OverlayType::Unknown;
  uint32_t maximumSizeMb = 0;
  uint32_t warningThresholdMb = 0;
  uint32_t criticalThresholdMb = 0;
  bool operator==(const OverlayConfig&) const = default;
};

// nullopt preserves the observed field. Type/capacity edits require Current UWF
// disabled; threshold edits do not.
struct OverlayConfigDelta {
  std::optional<OverlayType> type{};
  std::optional<uint32_t> maximumSizeMb{};
  std::optional<uint32_t> warningThresholdMb{};
  std::optional<uint32_t> criticalThresholdMb{};

  [[nodiscard]] bool empty() const { return !type && !maximumSizeMb && !warningThresholdMb && !criticalThresholdMb; }
  [[nodiscard]] bool touchesTypeOrSize() const { return type.has_value() || maximumSizeMb.has_value(); }
  bool operator==(const OverlayConfigDelta&) const = default;
};

// Read-only usage of the running overlay, separate from its configured capacity.
struct OverlayRuntime {
  uint32_t availableSpaceMb = 0;
  uint32_t currentConsumptionMb = 0;
  std::optional<std::uint32_t> romDisposition{};
  std::optional<bool> fullCommit{};
  std::optional<bool> hormEnabled{};
  ObservedOverlayFlags currentOverlayFlags{};
  std::optional<bool> systemVolumeProtected{};
};

enum class OverlayUsageSeverity { Normal, Warning, Critical };

[[nodiscard]] constexpr uint64_t overlayTotalMb(const OverlayRuntime& runtime) {
  return static_cast<uint64_t>(runtime.currentConsumptionMb) + runtime.availableSpaceMb;
}
[[nodiscard]] constexpr OverlayUsageSeverity overlayUsageSeverity(uint32_t usedMb, uint32_t warningMb, uint32_t criticalMb) {
  return criticalMb && usedMb >= criticalMb ? OverlayUsageSeverity::Critical
         : warningMb && usedMb >= warningMb ? OverlayUsageSeverity::Warning
                                            : OverlayUsageSeverity::Normal;
}

enum class VolumeBinding { DriveLetter, VolumeId };

struct VolumeRecord {
  std::string volumeName;   // Volume{GUID}, without the device-path prefix.
  std::string driveLetter;  // Uppercase drive letter plus colon, or empty.
  bool isProtected = false;
  VolumeBinding binding = VolumeBinding::DriveLetter;
  // Actual mount observed with this snapshot; known empty means unmounted.
  std::optional<std::string> physicalDriveLetter{};
};

struct SessionSnapshot {
  FilterState filter;
  OverlayConfig overlay;
  std::vector<VolumeRecord> volumes;
  // Original provider patterns, keyed by VolumeRecord::volumeName. An apparent
  // drive/GUID prefix inside a pattern is literal, not a separate volume address.
  std::map<std::string, std::vector<std::string>> fileExclusions;
  std::vector<std::string> registryExclusions;  // Global across volumes.
  // Built-in persistence observations are backend-dependent (CSP Next omits DomainSecretKey;
  // CSP/Native omit PersistTSCAL); nullopt preserves an unobserved state instead of fabricating false.
  std::optional<bool> persistDomainSecretKey{};
  std::optional<bool> persistTSCAL{};
  // False when the provider returned a best-effort partial volume list (e.g. WMI)
  // that may omit configured offline or unenumerated volumes.
  bool volumeInventoryComplete = true;
  // Canonical lowercase GUIDs explicitly confirmed absent in this session when
  // volumeInventoryComplete is false.
  std::set<std::string> confirmedAbsentVolumes;
  std::optional<bool> servicingEnabled{};
};

struct UwfSnapshot {
  SessionSnapshot current;
  SessionSnapshot next;
  OverlayRuntime runtime;
  bool uwfAvailable = false;  // Required UWF observations completed successfully.
  bool elevated = false;
  std::string unavailableReason;  // UTF-8 diagnostic when UWF is unavailable.
};

// Missing observations never grant permission to register a physical volume.
// File-system capabilities and existing UWF membership are separate concerns.
struct PhysicalVolumeFacts {
  std::optional<bool> fixedMedia;
  std::optional<bool> supportedBus;
};

enum class PhysicalVolumeAdmission { Unknown, Eligible, NotFixedMedia, UnsupportedBus };

[[nodiscard]] constexpr PhysicalVolumeAdmission physicalVolumeAdmission(const PhysicalVolumeFacts& facts) {
  if (!facts.fixedMedia) return PhysicalVolumeAdmission::Unknown;
  if (!*facts.fixedMedia) return PhysicalVolumeAdmission::NotFixedMedia;
  if (!facts.supportedBus) return PhysicalVolumeAdmission::Unknown;
  return *facts.supportedBus ? PhysicalVolumeAdmission::Eligible : PhysicalVolumeAdmission::UnsupportedBus;
}

// Inventory classification; new registration also requires PhysicalVolumeFacts.
// Failed physical discovery does not remove access to existing registrations.
enum class VolumeSupport : int {
  Supported,  // NTFS/FAT/FAT32 support file exclusions and commits.
  NotFixedLocalDisk,
  ExceedsMaxSize,     // Exceeds kMaxProtectedVolumeBytes.
  FileSystemLimited,  // Protection only; no file exclusions or commits.
};

[[nodiscard]] constexpr bool supportsVolumeProtection(const VolumeSupport support) noexcept {
  return support == VolumeSupport::Supported || support == VolumeSupport::FileSystemLimited;
}

[[nodiscard]] constexpr bool supportsFileOverlayOperations(const VolumeSupport support) noexcept { return support == VolumeSupport::Supported; }

struct VolumeInfo {
  std::string driveLetter;  // Uppercase drive letter plus colon, or empty.
  std::string volumeName;   // Device-prefixed volume path (\\?\Volume{GUID}\), or empty.
  std::string fileSystem;
  std::string label;
  std::optional<uint64_t> totalBytes{};
  std::optional<uint64_t> freeBytes{};
  VolumeSupport support = VolumeSupport::Supported;
  PhysicalVolumeFacts physical{};
  bool identityReadFailed = false;  // A failed lookup leaves the GUID unknown. An ordinary unmapped drive has no GUID.
};

[[nodiscard]] inline bool canRegisterVolume(const VolumeInfo& volume) {
  return supportsVolumeProtection(volume.support) && !volume.volumeName.empty() &&
         physicalVolumeAdmission(volume.physical) == PhysicalVolumeAdmission::Eligible;
}

// Draft lists sort and deduplicate to one representative per identity. Published snapshots retain every entry.
void sortUniqueExclusions(std::vector<std::string>& items);
void sortSnapshot(UwfSnapshot& snapshot);

// Explicit unapplied intents; nullopt leaves a scalar unchanged. Bulk-operation
// exceptions may intentionally equal the original baseline.
struct PendingChanges {
  std::optional<bool> setFilterEnabled;
  OverlayConfigDelta setOverlay;
  std::map<std::string, bool> volumeProtect;                             // Key: drive letter or canonical volume GUID.
  std::map<std::string, VolumeBinding> volumeBindings;                   // Key: drive letter or canonical volume GUID.
  std::map<std::string, std::vector<std::string>> addFileExclusions;     // Key: drive letter or canonical volume GUID.
  std::map<std::string, std::vector<std::string>> removeFileExclusions;  // Key: drive letter or canonical volume GUID.
  std::vector<std::string> addRegistryExclusions;
  std::vector<std::string> removeRegistryExclusions;
  std::optional<bool> setPersistDomainSecretKey;
  std::optional<bool> setPersistTSCAL;

  [[nodiscard]] bool empty() const;
  // Count scalar edits and individual exclusion additions/removals.
  [[nodiscard]] std::size_t count() const;
  void clear();
};

}  // namespace uwf::core
