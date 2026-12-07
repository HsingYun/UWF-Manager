// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "FakeUwfSystem.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "domain/uwf/model/OverlayType.h"
#include "domain/uwf/policies/CommitPolicy.h"
#include "domain/uwf/policies/ExclusionPolicy.h"
#include "domain/uwf/policies/UwfConstraints.h"
#include "foundation/paths/DriveLetter.h"
#include "foundation/paths/RegistryPath.h"
#include "foundation/text/ObjectNameComparison.h"
#include "foundation/text/StringUtil.h"
#include "foundation/text/Utf8.h"

namespace uwf::simulation {
namespace {
using namespace compat;
using Fake = FakeUwfBackend;
using ModelFailure = Fake::System::Failure;
using State = Fake::State;
using Configuration = Fake::Configuration;
using Checkpoint = Fake::System::Checkpoint;
constexpr std::uint64_t bytesPerMb = 1024 * 1024;
constexpr auto ram = static_cast<std::uint32_t>(core::OverlayType::RAM);
constexpr auto disk = static_cast<std::uint32_t>(core::OverlayType::Disk);
constexpr auto preserve = static_cast<std::uint32_t>(ResetMode::Preserve);
constexpr auto clear = static_cast<std::uint32_t>(ResetMode::Clear);
constexpr auto commitReset = static_cast<std::uint32_t>(ResetMode::Commit);
constexpr auto saved = static_cast<std::uint32_t>(ResetMode::Saved);
constexpr std::uint32_t romFilterChange = disposition::filterChange;
constexpr std::uint32_t romHormPreparation = disposition::horm;
constexpr std::uint32_t romFullCommit = disposition::fullCommit;

bool reservedFile(const State& state, const Fake::FileAddress& address) {
  return equalAsciiInsensitive(address.path, "\\pagefile.sys") ||
         (state.runtime.host.systemVolumeId == address.volume &&
          (equalAsciiInsensitive(address.path, "\\hiberfil.sys") || equalAsciiInsensitive(address.path, "\\UWFSWAP.SYS")));
}

std::u16string objectName(const std::string_view value) {
  if (value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) throw std::length_error("The simulated object name is too long");
  auto result = utf8ToUtf16(value);
  if (!result) throw std::invalid_argument("The simulated object name is not valid UTF-8");
  return std::move(*result);
}
int compareObjectNames(const std::u16string_view left, const std::u16string_view right) { return uwf::compareObjectNames(left, right); }
int compareObjectIdentity(const std::string_view left, const std::string_view right) { return compareObjectNames(objectName(left), objectName(right)); }
bool sameObjectIdentity(const std::string_view left, const std::string_view right) { return compareObjectIdentity(left, right) == 0; }
std::string pathSeparators(std::string path) {
  std::replace(path.begin(), path.end(), '/', '\\');
  while (path.size() > 1 && path.back() == '\\') path.pop_back();
  return path;
}
std::string filePath(std::string path) {
  path = pathSeparators(std::move(path));
  if (path.size() >= 2 && path[1] == ':') path.erase(0, 2);
  if (path.empty() || path.front() != '\\') path.insert(path.begin(), '\\');
  return path;
}
std::string registryKey(const std::string& key) { return regkey::expandHive(key); }
std::string registryObjectKey(const std::string& key, const std::uint32_t currentControlSet) {
  const auto translated = core::registryDriverObjectName(objectName(key), currentControlSet);
  const auto result = utf16ToUtf8(translated);
  if (!result) throw std::invalid_argument("The simulated registry object name is not valid UTF-16");
  return *result;
}
bool objectWithin(const std::string_view candidate, const std::string_view root) {
  const auto candidateName = objectName(candidate);
  const auto rootName = objectName(root);
  if (candidateName.size() < rootName.size() || compareObjectNames(std::u16string_view(candidateName).substr(0, rootName.size()), rootName) != 0) return false;
  return candidateName.size() == rootName.size() || (rootName.size() == 1 && rootName.front() == '\\') || candidateName[rootName.size()] == '\\';
}
template <class Evaluate>
core::ExclusionEffects exclusionEffects(const std::string_view pattern, const std::string_view target, Evaluate evaluate) {
  const auto stored = objectName(pattern);
  const auto actual = objectName(target);
  return evaluate(std::u16string_view(stored), std::u16string_view(actual));
}
bool driverExcluded(const std::vector<std::string>& exclusions, const std::string& path) {
  return std::ranges::any_of(exclusions,
                             [&path](const auto& exclusion) { return exclusionEffects(exclusion, path, core::fileExclusionEffects).driverBypassesWrites; });
}
bool configuredExcluded(const std::vector<std::string>& exclusions, const std::string& path) {
  return std::ranges::any_of(exclusions,
                             [&path](const auto& exclusion) { return exclusionEffects(exclusion, path, core::fileExclusionEffects).managementSkipsCommit; });
}
void require(const bool condition, const ErrorKind kind, const char* message) {
  if (!condition) throw ModelFailure{kind, message};
}
Configuration& config(State& state, const Session session) { return session == Session::Current ? state.current : state.next; }
const Fake::VolumeConfiguration& volume(const Configuration& configuration, const std::string& id) {
  const auto found = configuration.volumes.find(id);
  require(found != configuration.volumes.end(), ErrorKind::NotFound, "The UWF volume is not configured in this session");
  return found->second;
}
Fake::VolumeConfiguration& volume(Configuration& configuration, const std::string& id) {
  const auto found = configuration.volumes.find(id);
  require(found != configuration.volumes.end(), ErrorKind::NotFound, "The UWF volume is not configured in this session");
  return found->second;
}
std::optional<VolumeAdmission> volumeEligibility(const Fake::Runtime& runtime, const std::string& id) {
  const auto found = runtime.host.physicalVolumes.find(id);
  return found == runtime.host.physicalVolumes.end() ? runtime.host.defaultVolumeEligibility : std::optional{found->second};
}
bool persistentDisk(const Configuration& configuration) { return configuration.overlayType == disk && (configuration.overlayFlags & flags::persistent) != 0; }
bool fullCommit(const State& state) { return (state.runtime.horm.romDisposition & romFullCommit) != 0; }
bool controlPresent(const State& state) {
  require(state.runtime.host.controlDeviceObservationAvailable, ErrorKind::Unavailable, "The UWF control-device presence observation is unavailable");
  return state.runtime.host.controlDevicePresent.value_or(state.current.filterEnabled);
}
bool readOnlyMedia(const State& state) {
  if (state.runtime.horm.enabled) return true;
  return (state.current.overlayFlags & flags::readOnlyMedia) != 0 &&
         (fullCommit(state) || (state.runtime.horm.romDisposition & (romFilterChange | romHormPreparation)) == 0);
}
bool registryExcluded(const State& state, const std::string& key, const bool management) {
  const auto& configuration = state.current;
  const auto covered = [&](const std::string_view exclusion) {
    const auto effects = exclusionEffects(exclusion, key, [&](const auto pattern, const auto target) {
      return core::registryExclusionEffects(pattern, target, state.runtime.host.currentControlSet);
    });
    return management ? effects.managementSkipsCommit : effects.driverBypassesWrites;
  };
  return std::ranges::any_of(configuration.registryExclusions, covered) ||
         (configuration.persistDomainSecretKey && covered("HKEY_LOCAL_MACHINE\\SECURITY\\Policy\\Secrets\\$MACHINE.ACC")) ||
         (configuration.persistTscal && covered("HKEY_LOCAL_MACHINE\\Software\\Microsoft\\MSLicensing"));
}
bool protectedFile(const State& state, const Fake::FileAddress& address) {
  const auto found = state.current.volumes.find(address.volume);
  return state.current.filterEnabled && !fullCommit(state) && found != state.current.volumes.end() && found->second.volume.protectedVolume &&
         (readOnlyMedia(state) || !driverExcluded(found->second.fileExclusions, address.path));
}
bool knownSystemVolumeProtected(const State& state) {
  require(state.runtime.host.systemVolumeId.has_value(), ErrorKind::Unavailable, "The simulated system volume identity is unavailable");
  const auto found = state.current.volumes.find(*state.runtime.host.systemVolumeId);
  return found != state.current.volumes.end() && found->second.volume.protectedVolume;
}
bool protectedRegistry(const State& state, const Fake::RegistryAddress& address) {
  return state.current.filterEnabled && knownSystemVolumeProtected(state) && !fullCommit(state) &&
         (readOnlyMedia(state) || !registryExcluded(state, address.key, false));
}
Fake::FileAddress fileAddress(std::string id, std::string path) { return {normalizeVolumeId(std::move(id)), filePath(std::move(path))}; }
Fake::RegistryAddress registryAddress(std::string key, std::string name, const std::uint32_t currentControlSet) {
  return {registryObjectKey(key, currentControlSet), std::move(name)};
}

template <class Map, class Key>
std::optional<std::string> lookup(const Map& entries, const Key& address) {
  const auto found = entries.find(address);
  if (found == entries.end()) return {};
  return found->second;
}
template <class Map, class Overlay, class Key>
std::optional<std::string> visible(const Map& durable, const Overlay& overlay, const Key& address) {
  const auto changed = overlay.find(address);
  return changed != overlay.end() ? changed->second : lookup(durable, address);
}
template <class Durable, class Overlay, class Predicate>
void commitChanges(Durable& durable, Overlay& overlay, Predicate matches) {
  for (auto entry = overlay.begin(); entry != overlay.end();) {
    if (!matches(entry->first)) {
      ++entry;
      continue;
    }
    if (entry->second)
      durable.insert_or_assign(entry->first, *entry->second);
    else
      durable.erase(entry->first);
    entry = overlay.erase(entry);
  }
}
template <class Durable, class Overlay, class Key>
void commitEntry(Durable& durable, Overlay& overlay, const Key& address) {
  const auto entry = overlay.find(address);
  if (entry == overlay.end()) return;
  if (entry->second)
    durable.insert_or_assign(entry->first, *entry->second);
  else
    durable.erase(entry->first);
  overlay.erase(entry);
}
template <class Set, class Map, class Key>
bool visibleObject(const Set& durable, const Map& overlay, const Key& target) {
  const auto changed = overlay.find(target);
  return changed == overlay.end() ? durable.contains(target) : changed->second;
}
template <class Set, class Map>
void commitObjects(Set& durable, Map& overlay) {
  for (const auto& [target, exists] : overlay) {
    if (exists)
      durable.insert(target);
    else
      durable.erase(target);
  }
  overlay.clear();
}
bool isVisibleDirectory(const State& state, const Fake::FileAddress& target) {
  return visibleObject(state.durable.directories, state.overlay.directories, target);
}
bool visibleRegistryKey(const State& state, const std::string& key) { return visibleObject(state.durable.registryKeys, state.overlay.registryKeys, key); }
void refreshCommitPending(State& state) {
  for (auto& [id, configured] : state.current.volumes) {
    const auto first = state.overlay.files.lower_bound(Fake::FileAddress{id, {}});
    configured.volume.commitPending = first != state.overlay.files.end() && first->first.volume == id;
  }
}
void applyFileWrite(State& state, const Fake::FileAddress& address, std::optional<std::string> contents) {
  if (protectedFile(state, address))
    state.overlay.files.insert_or_assign(address, std::move(contents));
  else {
    state.partialPersistentFiles.erase(address);
    if (contents)
      state.durable.files.insert_or_assign(address, std::move(*contents));
    else
      state.durable.files.erase(address);
    state.overlay.files.erase(address);
  }
  state.runtime.diagnostics.usageOverride.reset();
  refreshCommitPending(state);
}
void commitFilterOverlay(State& state, const std::string& id, const Fake::FullCommitFilterOutcome& outcome) {
  // Full-volume commit frees the overlay and enables write-through even after copy failure.
  // Completed-copy evidence is per filter; failed cluster contents remain indeterminate.
  for (auto entry = state.overlay.files.begin(); entry != state.overlay.files.end();) {
    if (entry->first.volume != id) {
      ++entry;
      continue;
    }
    const auto address = entry->first;
    const auto witnessed = [&](const auto& paths) {
      return std::ranges::any_of(paths, [&](const auto& path) { return sameObjectIdentity(path, address.path); });
    };
    if (!outcome.copyFails || witnessed(outcome.completedFilePaths)) {
      if (entry->second)
        state.durable.files.insert_or_assign(address, *entry->second);
      else
        state.durable.files.erase(address);
      state.partialPersistentFiles.erase(address);
    } else if (witnessed(outcome.indeterminateFilePaths)) {
      state.durable.files.erase(address);
      state.partialPersistentFiles.insert_or_assign(address, State::PartialFile{});
    }
    entry = state.overlay.files.erase(entry);
  }
  for (auto entry = state.overlay.directories.begin(); entry != state.overlay.directories.end();) {
    if (entry->first.volume != id) {
      ++entry;
      continue;
    }
    if (!outcome.copyFails) {
      if (entry->second)
        state.durable.directories.insert(entry->first);
      else
        state.durable.directories.erase(entry->first);
    }
    entry = state.overlay.directories.erase(entry);
  }
  if (state.runtime.host.systemVolumeId && id == *state.runtime.host.systemVolumeId) {
    if (!outcome.copyFails || outcome.registryCopyCompleted) {
      commitChanges(state.durable.registry, state.overlay.registry, [](const auto&) { return true; });
      commitObjects(state.durable.registryKeys, state.overlay.registryKeys);
    } else {
      state.overlay.registry.clear();
      state.overlay.registryKeys.clear();
    }
  }
}
void applyRegistryWrite(State& state, const Fake::RegistryAddress& address, std::optional<std::string> contents) {
  if (contents) {
    if (protectedRegistry(state, address))
      state.overlay.registryKeys.insert_or_assign(address.key, true);
    else
      state.durable.registryKeys.insert(address.key);
  }
  if (protectedRegistry(state, address))
    state.overlay.registry.insert_or_assign(address, std::move(contents));
  else {
    if (contents)
      state.durable.registry.insert_or_assign(address, std::move(*contents));
    else
      state.durable.registry.erase(address);
    state.overlay.registry.erase(address);
  }
  state.runtime.diagnostics.usageOverride.reset();
}
void changeOverlayType(State& state, const std::uint32_t type, const bool requireMinDiskSize = true) {
  require(core::overlayTypeFromValue(type) != core::OverlayType::Unknown, ErrorKind::InvalidArgument, "The overlay type must be RAM or Disk");
  if (state.next.overlayType == type) return;
  require(!state.current.filterEnabled, ErrorKind::AccessDenied, "Changing the overlay type requires UWF to be disabled in the current session");
  if (type == disk) {
    if (requireMinDiskSize)
      require(core::validOverlayTarget(core::OverlayType::Disk, state.next.maximumOverlaySize), ErrorKind::InvalidArgument,
              "Disk overlay maximum size must be between 1024 MB and the signed 32-bit megabyte limit");
    else
      require(state.next.maximumOverlaySize > 0 && state.next.maximumOverlaySize <= core::kDiskOverlayMaxSizeMb, ErrorKind::InvalidArgument,
              "Disk swapfile overlay maximum size must be between 1 MB and the signed 32-bit megabyte limit");
    state.next.overlayFlags |= flags::passthrough;
  } else {
    state.next.overlayFlags &= ~(flags::passthrough | flags::persistent);
  }
  state.next.overlayType = type;
}
void changePersistentReset(State& state, const std::uint32_t desired) {
  if (controlPresent(state)) {
    require(desired == preserve || desired == clear, ErrorKind::InvalidArgument, "The control API accepts reset states 0 and 1");
    const bool activeFilters =
        state.current.filterEnabled && std::ranges::any_of(state.current.volumes, [](const auto& entry) { return entry.second.volume.protectedVolume; });
    // The global control driver logs a failing filter request and returns
    // success without updating its cached getter value. Model that distinction.
    if (activeFilters && (state.current.overlayFlags & flags::persistent) == 0) return;
    if (activeFilters) {
      state.runtime.reset.rollbackState = desired;
      if (state.runtime.reset.headerWriteFails) return;
    }
    state.runtime.reset.state = desired;
  } else if (state.next.overlayType == disk) {
    state.next.overlayFlags |= flags::passthrough;
  } else if (state.next.overlayType != ram) {
    throw ModelFailure{ErrorKind::Protocol, "The Next overlay type is not recognized by the no-device reset fallback", Effect::None,
                       static_cast<std::int32_t>(0x8007000du), true};
  }
}
void changeFilterEnabled(State& state, const bool enabled) {
  if (state.current.filterEnabled) {
    if (!controlPresent(state))
      throw ModelFailure{ErrorKind::Unavailable, "The UWF volume control device is unavailable", Effect::None, static_cast<std::int32_t>(0x8000ffffu), true};
    if ((state.current.overlayFlags & flags::readOnlyMedia) != 0) {
      const auto disposition = state.runtime.horm.romDisposition;
      if (disposition != 0 && (disposition & (romFilterChange | romFullCommit)) == 0)
        throw ModelFailure{ErrorKind::Conflict,
                           "The current ROM disposition does not permit a filter change",
                           Effect::None,
                           0xc0000184LL,
                           true,
                           static_cast<std::int32_t>(0x80070016u)};
      state.runtime.horm.romDisposition |= romFilterChange;
    }
  }
  // Filter enable/disable reads and validates Next OverlayType after the
  // Current disposition request, before reset selection and the Next flag.
  // A prior disposition transition is not rolled back by invalid metadata.
  if (core::overlayTypeFromValue(state.next.overlayType) == core::OverlayType::Unknown)
    throw ModelFailure{ErrorKind::Protocol, "The Next overlay type is not recognized", state.current.filterEnabled ? Effect::Uncertain : Effect::None,
                       static_cast<std::int32_t>(0x8007000du), true};
  changePersistentReset(state, state.current.filterEnabled != enabled || state.current.servicingEnabled != state.next.servicingEnabled ? clear : preserve);
  state.next.filterEnabled = enabled;
}
void leaveServicing(State& state) {
  if (!state.runtime.servicing.savedFilterEnabled) {
    state.runtime.servicing.status = Fake::ServicingStatus::Failed;
    return;
  }
  try {
    // The native exit transition enables a previously enabled filter. A saved
    // zero does not issue a filter-disable command.
    if (*state.runtime.servicing.savedFilterEnabled) changeFilterEnabled(state, true);
    state.runtime.servicing.status = Fake::ServicingStatus::Completed;
  } catch (const ModelFailure&) {
    // Servicing exit reports status-update completion even after restoration failure; retain the Failed runtime status.
    state.runtime.servicing.status = Fake::ServicingStatus::Failed;
  }
}
void changeServicingEnabled(State& state, const bool enabled) {
  changePersistentReset(state, state.current.filterEnabled == state.next.filterEnabled && state.current.servicingEnabled == enabled ? preserve : clear);
  state.next.servicingEnabled = enabled;
  // Servicing transitions write the static flag before starting the runtime
  // transition. Any later failure must retain that earlier write's effect.
  try {
    switch (state.runtime.servicing.status) {
      case Fake::ServicingStatus::NotStarted:
        if (!enabled) return;  // Disabling while not started is normalized to a no-op.
        break;
      case Fake::ServicingStatus::Started:
        if (enabled) return;
        [[fallthrough]];
      case Fake::ServicingStatus::Failed:
        if (!enabled) {
          leaveServicing(state);
          return;
        }
        break;
      case Fake::ServicingStatus::Completed:
      default:
        constexpr std::int64_t invalidData = static_cast<std::int32_t>(0x8007000du);
        throw ModelFailure{ErrorKind::Failed, "The captured servicing transition rejects this runtime status", Effect::Uncertain, invalidData, true};
    }
    state.runtime.servicing.savedFilterEnabled = state.next.filterEnabled;
    try {
      changeFilterEnabled(state, false);
    } catch (const ModelFailure&) {
      leaveServicing(state);
      state.runtime.servicing.status = Fake::ServicingStatus::Failed;
      throw;
    }
    state.runtime.servicing.status = Fake::ServicingStatus::Started;
  } catch (ModelFailure& failure) {
    failure.effect = Effect::Uncertain;
    throw;
  }
}
void changeHormEnabled(State& state, const bool enabled) {
  // HORM transitions inspect Current overlay type and flags directly, even if
  // public getters do not separately expose them.
  if (!controlPresent(state))
    throw ModelFailure{ErrorKind::Unavailable, "The UWF volume control device is unavailable", Effect::None, static_cast<std::int32_t>(0x8007070du), true};
  if (state.runtime.horm.enabled == enabled) return;
  if (enabled) {
    const auto requireState = [](const bool condition, const ErrorKind stageKind, const char* message) {
      if (!condition) throw ModelFailure{stageKind, message, Effect::None, static_cast<std::int32_t>(0x8007070du), true};
    };
    requireState(state.runtime.horm.hiberfileExists, ErrorKind::NotFound, "HORM requires a hibernation file");
    requireState(state.current.overlayFlags == flags::readOnlyMedia, ErrorKind::Conflict, "HORM requires exactly the loaded Read-Only Media overlay flags");
    requireState(state.current.filterEnabled, ErrorKind::Conflict, "HORM requires an active UWF filter");
    requireState(state.current.overlayType == ram, ErrorKind::Conflict, "HORM requires a loaded RAM overlay");
    require(state.runtime.horm.fixedVolumeSafety != Fake::SafetyObservation::Unknown, ErrorKind::Unavailable,
            "The fixed/mounted volume HORM safety observation is unavailable");
    requireState(state.runtime.horm.fixedVolumeSafety == Fake::SafetyObservation::Satisfied, ErrorKind::Conflict,
                 "The observed fixed/mounted volume HORM safety check failed");
    if (state.runtime.horm.romDisposition != 0)
      throw ModelFailure{ErrorKind::Conflict,
                         "HORM preparation requires an unchanged ROM disposition",
                         Effect::None,
                         0xc0000184LL,
                         true,
                         static_cast<std::int32_t>(0x80070016u)};
    state.runtime.horm.romDisposition = romHormPreparation;
    // Mounted-filter/token safety follows disposition preparation. Failure
    // retains that acknowledged effect even though the HORM setting rolls back.
    if (state.runtime.horm.finalSafety != Fake::SafetyObservation::Satisfied)
      throw ModelFailure{state.runtime.horm.finalSafety == Fake::SafetyObservation::Unknown ? ErrorKind::Unavailable : ErrorKind::Conflict,
                         "The final HORM mounted-filter/token safety check did not succeed", Effect::Uncertain};
  } else {
    // Both enabling and disabling HORM require the loaded Read-Only Media flag.
    if ((state.current.overlayFlags & flags::readOnlyMedia) == 0)
      throw ModelFailure{ErrorKind::Conflict,
                         "Disabling HORM requires the loaded Read-Only Media overlay flag",
                         Effect::None,
                         0xc0000184LL,
                         true,
                         static_cast<std::int32_t>(0x80070016u)};
    // Disabling HORM sets the filter-change disposition bit without clearing the HORM bit.
    state.runtime.horm.romDisposition |= romFilterChange;
  }
  state.runtime.horm.enabled = enabled;
}
std::size_t utf16Length(const std::string_view text) { return objectName(text).size(); }
void validateRegistryExclusion(const std::string& key) {
  const auto name = objectName(key);
  const auto error = core::registryExclusionError(std::u16string_view(name));
  require(error == core::RegistryExclusionError::None, ErrorKind::InvalidArgument, "The registry exclusion target is invalid");
}
void validateFileExclusion(const State& state, const std::string& id, const std::string& original) {
  const auto name = objectName(original);
  const auto error = core::fileExclusionError(std::u16string_view(name));
  require(error == core::FileExclusionError::None, ErrorKind::InvalidArgument, "The file exclusion path has invalid characters or length");
  const auto address = fileAddress(id, original);
  require(address.path != "\\" || !isVisibleDirectory(state, address), ErrorKind::InvalidArgument, "An existing volume root directory cannot be excluded");
  require(state.runtime.commits.pagingFilesValidation != Fake::SafetyObservation::Unknown, ErrorKind::Unavailable,
          "The captured PagingFiles exclusion-validation context is unknown");
  require(state.runtime.commits.pagingFilesValidation == Fake::SafetyObservation::Satisfied, ErrorKind::InvalidArgument,
          "The captured global PagingFiles context rejects file exclusions");
}
std::optional<std::size_t> fileMaintenancePrefixUnits(const State& state, const std::string& volumeId, const bool deletion) {
  const auto current = state.current.volumes.find(volumeId);
  if (current == state.current.volumes.end()) return std::nullopt;
  const auto& configured = current->second.volume.driveLetter;
  if (configured && !configured->empty()) return utf16Length(*configured);
  if (!deletion) return std::nullopt;
  const auto mount = state.runtime.host.fileMaintenancePrefixes.find(volumeId);
  if (mount != state.runtime.host.fileMaintenancePrefixes.end()) {
    if (drive::isDriveLetter(mount->second)) return mount->second.size();
    if (mount->second.empty()) return limits::volumeGuidFilePrefixUnits;
  }
  // File deletion may resolve a drive letter or fall back to the volume GUID.
  return std::nullopt;
}
template <class FileRequest>
void validateFileCommitLength(const State& state, const Fake::FileAddress& address, const FileRequest& request) {
  const auto prefix = fileMaintenancePrefixUnits(state, address.volume, std::is_same_v<FileRequest, CommitFileDeletion>);
  require(prefix.value_or(limits::minimumFilePrefixUnits) + utf16Length(request.path) < limits::fileMaintenanceBufferUnits, ErrorKind::InvalidArgument,
          "The combined volume prefix and file name exceed the captured management buffer");
}
void validateRegistryCommitTarget(const std::string& key, const std::optional<std::string>& value) {
  require(core::isRegistryCommitTargetAllowed(key, value.has_value()), ErrorKind::InvalidArgument,
          value ? "Registry value commits require HKLM" : "The whole registry key is reserved by UWF");
}
void validateRegistryCommitBuffer(const std::string& key, const std::optional<std::string>& value) {
  require(utf16Length(key) < limits::registryKeyBufferUnits && (!value || utf16Length(*value) < limits::registryValueBufferUnits), ErrorKind::InvalidArgument,
          "The registry target exceeds the captured commit request buffer");
}
void changeExclusion(std::vector<std::string>& exclusions, std::string path, const ExclusionAction action) {
  const auto found = std::ranges::find_if(exclusions, [&path](const auto& existing) { return equalAsciiInsensitive(existing, path); });
  switch (action) {
    case ExclusionAction::Add:
      if (found == exclusions.end()) exclusions.push_back(std::move(path));
      return;
    case ExclusionAction::Remove:
      if (found != exclusions.end()) exclusions.erase(found);
      return;
    case ExclusionAction::Clear:
    case ExclusionAction::Count:
      break;
  }
  throw ModelFailure{ErrorKind::InvalidArgument, "Unknown exclusion action"};
}
OverlayUsage overlayUsage(const State& state) {
  if (state.runtime.diagnostics.usageOverride) return *state.runtime.diagnostics.usageOverride;
  const bool active =
      state.current.filterEnabled && std::ranges::any_of(state.current.volumes, [](const auto& item) { return item.second.volume.protectedVolume; });
  if (!active) return {};
  std::uint64_t bytes = 0;
  for (const auto& [address, data] : state.overlay.files) {
    static_cast<void>(address);
    if (data) bytes += data->size();
  }
  for (const auto& [address, data] : state.overlay.registry) {
    static_cast<void>(address);
    if (data) bytes += data->size();
  }
  const auto used = static_cast<std::uint32_t>(std::min<std::uint64_t>(bytes / bytesPerMb, std::numeric_limits<std::uint32_t>::max()));
  return {used, used < state.current.maximumOverlaySize ? state.current.maximumOverlaySize - used : 0};
}

Value perform(State& state, const GetBoolean& request) {
  const auto& session = config(state, request.session);
  switch (request.property) {
    case BooleanProperty::FilterEnabled:
      return session.filterEnabled;
    case BooleanProperty::ShutdownPending:
      // Shutdown-pending queries default to false when the control device is
      // absent. A stale injected cache is not a device observation.
      return controlPresent(state) && state.runtime.host.shutdownPending;
    case BooleanProperty::HormEnabled:
      return state.runtime.horm.enabled;
    case BooleanProperty::ServicingEnabled:
      return session.servicingEnabled;
    case BooleanProperty::PersistDomainSecretKey:
      return session.persistDomainSecretKey;
    case BooleanProperty::PersistTscal:
      return session.persistTscal;
    case BooleanProperty::OverlayCommit:
      if (!controlPresent(state))
        throw ModelFailure{ErrorKind::Unavailable, "The UWF volume control device is unavailable", Effect::None, static_cast<std::int32_t>(0x8000ffffu), true};
      return fullCommit(state);
    case BooleanProperty::RegistryChangesAlwaysPersisted:
      throw ModelFailure{ErrorKind::Unsupported, "RegistryChangesAlwaysPersisted is a shared read-only observation"};
    case BooleanProperty::Count:
      break;
  }
  throw ModelFailure{ErrorKind::InvalidArgument, "Unknown boolean property"};
}
Value perform(State& state, const SetBoolean& request) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "This UWF operation requires an administrator");
  switch (request.property) {
    case BooleanProperty::FilterEnabled:
      changeFilterEnabled(state, request.value);
      break;
    case BooleanProperty::ShutdownPending:
      throw ModelFailure{ErrorKind::Unsupported, "ShutdownPending is read-only"};
    case BooleanProperty::RegistryChangesAlwaysPersisted:
      throw ModelFailure{ErrorKind::Unsupported, "RegistryChangesAlwaysPersisted is read-only"};
    case BooleanProperty::ServicingEnabled:
      changeServicingEnabled(state, request.value);
      break;
    case BooleanProperty::PersistDomainSecretKey:
      state.next.persistDomainSecretKey = request.value;
      break;
    case BooleanProperty::PersistTscal:
      state.next.persistTscal = request.value;
      break;
    case BooleanProperty::HormEnabled:
      changeHormEnabled(state, request.value);
      break;
    case BooleanProperty::OverlayCommit:
      require(request.value, ErrorKind::InvalidArgument, "OverlayCommit accepts only an enabled request");
      if (!controlPresent(state))
        throw ModelFailure{ErrorKind::Unavailable, "The UWF volume control device is unavailable", Effect::None, static_cast<std::int32_t>(0x8000ffffu), true};
      if ((state.current.overlayFlags & flags::readOnlyMedia) == 0) break;
      require(state.runtime.horm.romDisposition == 0 || fullCommit(state), ErrorKind::Conflict, "The current ROM disposition does not permit FullCommit");
      if (fullCommit(state)) break;
      state.runtime.horm.romDisposition = romFullCommit;
      for (const auto& [id, configured] : state.current.volumes) {
        if (!configured.volume.protectedVolume) continue;
        const auto observed = state.runtime.horm.fullCommitFilters.find(id);
        Fake::FullCommitFilterOutcome outcome;
        outcome.copyFails = state.runtime.horm.fullCommitCopyFails;
        if (observed != state.runtime.horm.fullCommitFilters.end()) outcome = observed->second;
        commitFilterOverlay(state, id, outcome);
      }
      state.runtime.diagnostics.usageOverride.reset();
      refreshCommitPending(state);
      break;
    default:
      throw ModelFailure{ErrorKind::InvalidArgument, "Unknown boolean property"};
  }
  return std::monostate{};
}
Value perform(State& state, const GetNumber& request) {
  const auto& session = config(state, request.session);
  switch (request.property) {
    case NumberProperty::OverlayType:
      return session.overlayType;
    case NumberProperty::MaximumOverlaySize:
      return session.maximumOverlaySize;
    case NumberProperty::WarningThreshold:
      return state.current.warningThreshold;
    case NumberProperty::CriticalThreshold:
      return state.current.criticalThreshold;
    case NumberProperty::OverlayFlags:
      return session.overlayFlags;
    case NumberProperty::ResetPersistentState:
      return controlPresent(state) ? state.runtime.reset.state : preserve;
    case NumberProperty::ResetPersistentStateSavedMode:
      return session.resetPersistentStateSavedMode;
    case NumberProperty::Count:
      break;
  }
  throw ModelFailure{ErrorKind::InvalidArgument, "Unknown numeric property"};
}
Value perform(State& state, const SetNumber& request) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "This UWF operation requires an administrator");
  switch (request.property) {
    case NumberProperty::OverlayType:
      changeOverlayType(state, request.value);
      break;
    case NumberProperty::MaximumOverlaySize:
      if (request.value == state.next.maximumOverlaySize) break;
      require(!state.current.filterEnabled, ErrorKind::AccessDenied, "Changing the overlay maximum size requires UWF to be disabled in the current session");
      if (state.next.overlayType == disk)
        require(core::validOverlayTarget(core::OverlayType::Disk, request.value), ErrorKind::InvalidArgument,
                "Disk overlay maximum size must be between 1024 MB and the signed 32-bit megabyte limit");
      state.next.maximumOverlaySize = request.value;
      break;
    case NumberProperty::WarningThreshold:
      state.current.warningThreshold = state.next.warningThreshold = request.value;
      break;
    case NumberProperty::CriticalThreshold:
      state.current.criticalThreshold = state.next.criticalThreshold = request.value;
      break;
    case NumberProperty::OverlayFlags:
      require(!state.current.filterEnabled, ErrorKind::AccessDenied, "Changing OverlayFlags requires UWF to be disabled in the current session");
      state.next.overlayFlags = request.value;
      break;
    case NumberProperty::ResetPersistentState: {
      require(request.value == preserve || request.value == clear || request.value == commitReset || request.value == saved, ErrorKind::InvalidArgument,
              "Unknown persistent overlay reset mode");
      const auto desired = request.value == saved ? state.current.resetPersistentStateSavedMode : request.value;
      changePersistentReset(state, desired);
      break;
    }
    case NumberProperty::ResetPersistentStateSavedMode:
      require(request.value == 1 || request.value == 2, ErrorKind::InvalidArgument, "The captured SavedMode wrapper accepts only 1 and 2");
      if (request.value != state.next.resetPersistentStateSavedMode) {
        require(request.value <= 1, ErrorKind::InvalidArgument, "The captured SavedMode static writer accepts only 0 and 1");
        state.next.resetPersistentStateSavedMode = request.value;
      }
      break;
    default:
      throw ModelFailure{ErrorKind::InvalidArgument, "Unknown numeric property"};
  }
  return std::monostate{};
}
Value perform(State& state, const GetOverlayUsage&) { return overlayUsage(state); }
Value perform(State& state, const GetVolumes& request) {
  std::vector<Volume> result;
  for (const auto& [id, configured] : config(state, request.session).volumes) {
    auto copy = configured.volume;
    copy.id = id;
    result.push_back(std::move(copy));
  }
  return VolumeInventory{std::move(result), true};
}
Value perform(State& state, const GetVolume& request) {
  const auto id = normalizeVolumeId(request.volume);
  auto copy = volume(config(state, request.session), id).volume;
  copy.id = id;
  return copy;
}
Value perform(State& state, const AddVolume& request) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Volume registration requires administrator access");
  const auto id = normalizeVolumeId(request.volume);
  require(!state.next.volumes.contains(id), ErrorKind::Conflict, "The UWF volume is already registered");
  const auto media = volumeEligibility(state.runtime, id);
  if (!media) throw ModelFailure{ErrorKind::Unavailable, "The physical volume eligibility is unavailable"};
  if (!media->protectionEligible)
    throw ModelFailure{ErrorKind::Conflict, "The physical volume cannot be registered with UWF", Effect::None, static_cast<std::int32_t>(0x80070032u), true};
  auto [found, inserted] = state.next.volumes.try_emplace(id);
  static_cast<void>(inserted);
  auto& added = found->second.volume;
  added.id = id;
  const auto mount = state.runtime.host.fileMaintenancePrefixes.find(id);
  added.driveLetter = toUpperAscii(request.driveLetter.empty() && mount != state.runtime.host.fileMaintenancePrefixes.end() ? mount->second : request.driveLetter);
  return std::monostate{};
}
Value perform(State& state, const RemoveVolume& request) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Volume removal requires administrator access");
  require(state.next.volumes.erase(normalizeVolumeId(request.volume)) != 0, ErrorKind::NotFound, "The UWF volume is not configured for the next session");
  return std::monostate{};
}
Value perform(State& state, const SetVolume& request) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Volume configuration requires administrator access");
  auto& target = volume(state.next, normalizeVolumeId(request.volume)).volume;
  switch (request.property) {
    case VolumeProperty::Protected:
      target.protectedVolume = request.value;
      break;
    case VolumeProperty::BindByDriveLetter: {
      if (target.bindByDriveLetter == request.value) break;
      // The native setter updates Binding before querying the device's media type.
      target.bindByDriveLetter = request.value;
      const auto media = volumeEligibility(state.runtime, target.id);
      if (!media) throw ModelFailure{ErrorKind::Unavailable, "The volume media type is unavailable", Effect::Uncertain};
      if (!media->fixedMedia)
        throw ModelFailure{ErrorKind::Conflict, "Volume binding requires fixed media", Effect::Uncertain, static_cast<std::int32_t>(0x80070032u), true};
      break;
    }
    default:
      throw ModelFailure{ErrorKind::InvalidArgument, "Unknown volume property"};
  }
  return std::monostate{};
}
Value perform(State& state, const GetVolumeProperty& request) {
  const auto& target = volume(config(state, request.session), normalizeVolumeId(request.volume)).volume;
  switch (request.property) {
    case VolumeProperty::Protected:
      return target.protectedVolume;
    case VolumeProperty::BindByDriveLetter:
      return target.bindByDriveLetter;
    case VolumeProperty::Count:
      break;
  }
  throw ModelFailure{ErrorKind::InvalidArgument, "Unknown volume property"};
}
Value perform(State& state, const GetFileExclusions& request) {
  return volume(config(state, request.session), normalizeVolumeId(request.volume)).fileExclusions;
}
Value perform(State& state, const EditFileExclusion& request) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Editing file exclusions requires administrator access");
  const auto id = normalizeVolumeId(request.volume);
  auto& exclusions = volume(state.next, id).fileExclusions;
  if (request.action == ExclusionAction::Add) validateFileExclusion(state, id, request.path);
  changeExclusion(exclusions, request.path, request.action);
  return std::monostate{};
}
Value perform(State& state, const GetRegistryExclusions& request) { return config(state, request.session).registryExclusions; }
Value perform(State& state, const EditRegistryExclusion& request) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Editing registry exclusions requires administrator access");
  if (request.action == ExclusionAction::Add) validateRegistryExclusion(request.key);
  changeExclusion(state.next.registryExclusions, request.key, request.action);
  return std::monostate{};
}
void requireActiveVolume(const State& state, const std::string& id) {
  require(state.current.filterEnabled && volume(state.current, id).volume.protectedVolume, ErrorKind::NotFound,
          "Overlay file enumeration requires an active protected volume");
}
void requirePersistentCommitView(State& state, const bool registry, const std::string& id = {}) {
  if (!registry) {
    const auto found = state.runtime.commits.fileViews.find(id);
    const auto ready = found == state.runtime.commits.fileViews.end() ? state.runtime.commits.defaultFileView : found->second;
    if (ready != Fake::PersistentView::Ready)
      throw ModelFailure{ErrorKind::Unavailable,
                         ready == Fake::PersistentView::Unknown ? "Persistent file-view readiness is unknown" : "The persistent file view is not ready",
                         Effect::None,
                         ready == Fake::PersistentView::NotReady ? 0xc00000a3LL : 0,
                         ready == Fake::PersistentView::NotReady,
                         ready == Fake::PersistentView::NotReady ? std::optional<std::int64_t>{static_cast<std::int32_t>(0x80070015u)} : std::nullopt};
    return;
  }
  require(state.runtime.commits.registryHive != Fake::RegistryHive::Unknown, ErrorKind::Unavailable, "Persistent hive readiness is unknown");
  if (state.runtime.commits.registryHive == Fake::RegistryHive::Ready) return;
  // ROM rejects creation of a backing hive; an already-cached hive needs no creation check.
  if (readOnlyMedia(state))
    throw ModelFailure{ErrorKind::Failed,
                       "Read-Only Media mode rejects creating the uncached persistent hive",
                       Effect::None,
                       0xc0000001LL,
                       true,
                       static_cast<std::int32_t>(0x8007001fu)};
  state.runtime.commits.registryHive = Fake::RegistryHive::Ready;
}
Value perform(State& state, const CommitFile& request, const Checkpoint& checkpoint) {
  const auto address = fileAddress(request.volume, request.path);
  // The native wrapper resolves Current registration before it can decide
  // whether the existing file needs an overlay commit.
  const auto& currentVolume = volume(state.current, address.volume);
  validateFileCommitLength(state, address, request);
  require(state.overlay.files.contains(address) || !state.partialPersistentFiles.contains(address), ErrorKind::Unavailable,
          "The finite model has no exact visible source bytes after a partial persistent copy");
  require(!isVisibleDirectory(state, address), ErrorKind::InvalidArgument, "A file commit does not accept a directory");
  require(visible(state.durable.files, state.overlay.files, address).has_value(), ErrorKind::NotFound, "The file does not exist");
  require(!reservedFile(state, address), ErrorKind::InvalidArgument, "The file is reserved by UWF and cannot be committed");
  if (configuredExcluded(currentVolume.fileExclusions, address.path)) return std::monostate{};
  if (!state.current.filterEnabled || !currentVolume.volume.protectedVolume) return std::monostate{};
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Active UWF file commit requires an administrator");
  requirePersistentCommitView(state, false, address.volume);
  if (!protectedFile(state, address)) return std::monostate{};
  const auto source = *visible(state.durable.files, state.overlay.files, address);
  auto& stages = state.fileCommitStages[address];
  stages.clear();
  const auto reached = [&](const Fake::FaultTiming stage) {
    stages.push_back(stage);
    checkpoint(stage, Effect::Uncertain);
  };
  // File data copy sets destination EOF before 64 KiB chunk writes; an unwritten tail remains indeterminate.
  state.durable.files.erase(address);
  State::PartialFile partial{.length = source.size(), .completedPrefix = {}};
  partial.completedPrefix.reserve(source.size());
  state.partialPersistentFiles.insert_or_assign(address, std::move(partial));
  if (source.empty()) {
    state.durable.files.insert_or_assign(address, source);
    state.partialPersistentFiles.erase(address);
  }
  reached(Fake::FaultTiming::AfterDestinationEof);
  constexpr std::size_t copyChunk = 0x10000;
  for (std::size_t copied = 0; copied < source.size();) {
    const std::size_t step = std::min(copyChunk, source.size() - copied);
    state.partialPersistentFiles.at(address).completedPrefix.append(source, copied, step);
    copied += step;
    if (copied == source.size()) {
      state.durable.files.insert_or_assign(address, source);
      state.partialPersistentFiles.erase(address);
    }
    reached(Fake::FaultTiming::AfterFileDataChunk);
  }
  state.durable.files.insert_or_assign(address, source);
  state.partialPersistentFiles.erase(address);
  reached(Fake::FaultTiming::AfterFileData);
  // Metadata commit order: EA -> alternate streams -> timestamps -> security.
  // Checkpoints record completed helpers without modeling security descriptors.
  for (const auto stage :
       {Fake::FaultTiming::AfterFileEa, Fake::FaultTiming::AfterFileAds, Fake::FaultTiming::AfterFileTime, Fake::FaultTiming::AfterFileSecurity})
    reached(stage);
  state.overlay.files.erase(address);
  state.runtime.diagnostics.usageOverride.reset();
  refreshCommitPending(state);
  return std::monostate{};
}
Value perform(State& state, const CommitFileDeletion& request, const Checkpoint& checkpoint) {
  const auto address = fileAddress(request.volume, request.path);
  const auto& currentVolume = volume(state.current, address.volume);
  validateFileCommitLength(state, address, request);
  const bool directory = isVisibleDirectory(state, address);
  require(directory || !reservedFile(state, address), ErrorKind::InvalidArgument, "The file is reserved by UWF and cannot be committed");
  require(!configuredExcluded(currentVolume.fileExclusions, address.path) && state.current.filterEnabled && currentVolume.volume.protectedVolume,
          ErrorKind::Conflict, "A deletion commit requires a target in the active overlay that is not excluded");
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Active UWF file deletion commit requires an administrator");
  const bool sourceIsPersistent = !protectedFile(state, address);
  requirePersistentCommitView(state, false, address.volume);
  require(directory || state.overlay.files.contains(address) || !state.partialPersistentFiles.contains(address), ErrorKind::Unavailable,
          "The finite model cannot observe the deletion source after a partial persistent copy");
  require(directory || visible(state.durable.files, state.overlay.files, address).has_value(), ErrorKind::NotFound, "The deletion target is not visible");
  if (directory) {
    const auto child = [&address](const auto& target) {
      return target.volume == address.volume && !sameObjectIdentity(target.path, address.path) && objectWithin(target.path, address.path);
    };
    const auto visibleFileChild = [&](const auto& item) {
      return child(item.first) && visible(state.durable.files, state.overlay.files, item.first).has_value();
    };
    const auto visibleDirectoryChild = [&](const auto& target) { return child(target) && isVisibleDirectory(state, target); };
    require(!std::ranges::any_of(state.durable.files, visibleFileChild) && !std::ranges::any_of(state.overlay.files, visibleFileChild) &&
                !std::ranges::any_of(state.durable.directories, visibleDirectoryChild) &&
                !std::ranges::any_of(state.overlay.directories, [&](const auto& item) { return visibleDirectoryChild(item.first); }),
            ErrorKind::Conflict, "Directory deletion is nonrecursive and requires its children to be deleted first");
    if (sourceIsPersistent)
      require(!std::ranges::any_of(state.durable.files, [&](const auto& item) { return child(item.first); }) &&
                  !std::ranges::any_of(state.durable.directories, child),
              ErrorKind::Conflict, "The source persistent directory still has children");
  }
  auto& progress = state.fileDeletions[address];
  progress = {};
  const auto savedFile = state.overlay.files.find(address);
  std::optional<std::optional<std::string>> savedFileOverlay;
  if (savedFile != state.overlay.files.end()) savedFileOverlay.emplace(savedFile->second);
  const auto savedDirectory = state.overlay.directories.find(address);
  const auto savedDirectoryOverlay = savedDirectory == state.overlay.directories.end() ? std::optional<bool>{} : savedDirectory->second;
  try {
    checkpoint(Fake::FaultTiming::AfterFileAccessAdjusted, Effect::Uncertain);
    if (directory)
      state.overlay.directories.insert_or_assign(address, false);
    else
      state.overlay.files.insert_or_assign(address, std::nullopt);
    progress.visibleDeleted = true;
    // A driver-only exclusion can make the source handle the base object.
    // Its first deletion already mutates the base; no second delete follows.
    if (sourceIsPersistent) {
      if (directory)
        state.durable.directories.erase(address);
      else
        state.durable.files.erase(address);
      state.partialPersistentFiles.erase(address);
      progress.persistentDeleted = true;
    }
    checkpoint(Fake::FaultTiming::AfterVisibleDeletion, Effect::Uncertain);
    if (!sourceIsPersistent) checkpoint(Fake::FaultTiming::BeforePersistentDeletion, Effect::Uncertain);
    if (directory) {
      const auto child = [&address](const auto& target) {
        return target.volume == address.volume && !sameObjectIdentity(target.path, address.path) && objectWithin(target.path, address.path);
      };
      if (std::ranges::any_of(state.durable.files, [&](const auto& item) { return child(item.first); }) ||
          std::ranges::any_of(state.durable.directories, child))
        throw ModelFailure{ErrorKind::Conflict, "The persistent directory still has children", Effect::Uncertain};
      state.durable.directories.erase(address);
      state.overlay.directories.erase(address);
    } else {
      state.durable.files.erase(address);
      state.overlay.files.erase(address);
      state.partialPersistentFiles.erase(address);
    }
    progress.persistentDeleted = true;
    if (!sourceIsPersistent) checkpoint(Fake::FaultTiming::AfterPersistentDeletion, Effect::Uncertain);
  } catch (const ModelFailure&) {
    if (progress.persistentDeleted) throw;
    // Failure after the visible delete attempts cancellation. Both cleanup
    // calls are best effort and must never replace the original code/kind.
    if (progress.visibleDeleted && !progress.persistentDeleted) {
      progress.compensationAttempted = true;
      try {
        checkpoint(Fake::FaultTiming::DuringDeleteCompensation, Effect::Uncertain);
        if (directory) {
          if (savedDirectoryOverlay)
            state.overlay.directories.insert_or_assign(address, *savedDirectoryOverlay);
          else
            state.overlay.directories.erase(address);
        } else if (savedFileOverlay) {
          state.overlay.files.insert_or_assign(address, *savedFileOverlay);
        } else {
          state.overlay.files.erase(address);
        }
        progress.compensationSucceeded = true;
      } catch (const ModelFailure&) {
      }
    }
    progress.permissionsRestoreAttempted = true;
    try {
      checkpoint(Fake::FaultTiming::DuringDeletePermissionsRestore, Effect::Uncertain);
      progress.permissionsRestoreSucceeded = true;
    } catch (const ModelFailure&) {
    }
    throw;
  }
  // Successful deletion proceeds directly to cleanup without running permission restore.
  state.runtime.diagnostics.usageOverride.reset();
  refreshCommitPending(state);
  return std::monostate{};
}
template <class R>
auto registryScope(const State& state, const R& request) {
  const auto key = registryObjectKey(request.key, state.runtime.host.currentControlSet);
  return [key, name = request.valueName](const Fake::RegistryAddress& address) {
    return sameObjectIdentity(address.key, key) && (!name || sameObjectIdentity(address.valueName, *name));
  };
}
Value perform(State& state, const CommitRegistry& request) {
  validateRegistryCommitTarget(registryKey(request.key), request.valueName);
  const auto address = registryAddress(request.key, *request.valueName, state.runtime.host.currentControlSet);
  require(visible(state.durable.registry, state.overlay.registry, address).has_value(), ErrorKind::NotFound, "The registry target does not exist");
  if (!state.current.filterEnabled || !knownSystemVolumeProtected(state) || registryExcluded(state, registryKey(request.key), true)) return std::monostate{};
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Active UWF registry commit requires an administrator");
  validateRegistryCommitBuffer(request.key, request.valueName);
  if (fullCommit(state)) return std::monostate{};
  requirePersistentCommitView(state, true);
  commitEntry(state.durable.registry, state.overlay.registry, address);
  state.durable.registryKeys.insert(address.key);
  state.runtime.diagnostics.usageOverride.reset();
  return std::monostate{};
}
Value perform(State& state, const CommitRegistryDeletion& request, const Checkpoint& checkpoint) {
  const auto expandedKey = registryKey(request.key);
  validateRegistryCommitTarget(expandedKey, request.valueName);
  require(state.current.filterEnabled && knownSystemVolumeProtected(state) && !registryExcluded(state, expandedKey, true), ErrorKind::Conflict,
          "A deletion commit requires a target in the active overlay");
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Active UWF registry deletion commit requires an administrator");
  validateRegistryCommitBuffer(request.key, request.valueName);
  // Non-HKLM hives are rejected at the registry-filter boundary after
  // management-layer exclusion and protection checks.
  const auto separator = expandedKey.find('\\');
  const auto hive = separator == std::string::npos ? std::string_view(expandedKey) : std::string_view(expandedKey).substr(0, separator);
  require(equalAsciiInsensitive(hive, "HKEY_LOCAL_MACHINE"), ErrorKind::InvalidArgument,
          "The UWF registry driver accepts only HKEY_LOCAL_MACHINE targets");
  // Protected deletion loads the persistent hive and synchronizes permissions
  // before deleting Current. ROM fails that prerequisite without deleting either.
  if (!fullCommit(state)) requirePersistentCommitView(state, true);
  const auto exactKey = registryObjectKey(request.key, state.runtime.host.currentControlSet);
  require(
      request.valueName
          ? visible(state.durable.registry, state.overlay.registry, registryAddress(exactKey, *request.valueName, state.runtime.host.currentControlSet)).has_value()
          : visibleRegistryKey(state, exactKey),
      ErrorKind::NotFound, "The registry deletion target is not visible");
  const auto matches = registryScope(state, request);
  const auto hasChild = [&exactKey](const auto& address) { return !sameObjectIdentity(address.key, exactKey) && objectWithin(address.key, exactKey); };
  if (!request.valueName) {
    const auto visibleChild = [&](const auto& entry) {
      return hasChild(entry.first) && visible(state.durable.registry, state.overlay.registry, entry.first).has_value();
    };
    const auto visibleKeyChild = [&](const auto& childKey) {
      return !sameObjectIdentity(childKey, exactKey) && objectWithin(childKey, exactKey) && visibleRegistryKey(state, childKey);
    };
    require(!std::ranges::any_of(state.durable.registry, visibleChild) && !std::ranges::any_of(state.overlay.registry, visibleChild) &&
                !std::ranges::any_of(state.durable.registryKeys, visibleKeyChild) &&
                !std::ranges::any_of(state.overlay.registryKeys, [&](const auto& item) { return visibleKeyChild(item.first); }),
            ErrorKind::Conflict, "Registry key deletion is nonrecursive and requires its subkeys to be deleted first");
  }
  // Deletion removes the visible target before deleting the base hive target.
  // A failure between these stages must remain uncertain.
  for (const auto& [address, contents] : state.durable.registry) {
    static_cast<void>(contents);
    if (matches(address)) state.overlay.registry.insert_or_assign(address, std::nullopt);
  }
  for (auto& [address, contents] : state.overlay.registry)
    if (matches(address)) contents.reset();
  if (!request.valueName) state.overlay.registryKeys.insert_or_assign(exactKey, false);
  state.runtime.diagnostics.usageOverride.reset();
  checkpoint(Fake::FaultTiming::AfterVisibleDeletion, Effect::Uncertain);
  if (!fullCommit(state) && !request.valueName &&
      (std::ranges::any_of(state.durable.registry, [&hasChild](const auto& entry) { return hasChild(entry.first); }) ||
       std::ranges::any_of(state.durable.registryKeys, [&](const auto& childKey) {
         return !sameObjectIdentity(childKey, exactKey) && objectWithin(childKey, exactKey);
       })))
    throw ModelFailure{ErrorKind::Conflict, "The persistent registry key still has subkeys", Effect::Uncertain};
  const auto entryMatches = [&matches](const auto& item) { return matches(item.first); };
  std::erase_if(state.durable.registry, entryMatches);
  std::erase_if(state.overlay.registry, entryMatches);
  if (!request.valueName) {
    state.durable.registryKeys.erase(exactKey);
    state.overlay.registryKeys.erase(exactKey);
  }
  return std::monostate{};
}
Value perform(State& state, const GetOverlayFiles& request) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Overlay file enumeration requires administrator access");
  const auto id = normalizeVolumeId(request.volume);
  requireActiveVolume(state, id);
  const auto explicitReport = state.runtime.diagnostics.candidateReports.find(id);
  if (explicitReport != state.runtime.diagnostics.candidateReports.end()) return explicitReport->second;
  require(state.runtime.diagnostics.clusterSizeBytes.has_value(), ErrorKind::Unavailable, "The diagnostic cluster-size observation is unknown");
  const auto cluster = static_cast<std::uint64_t>(*state.runtime.diagnostics.clusterSizeBytes);
  require(cluster != 0, ErrorKind::Protocol, "The diagnostic cluster-size observation is zero");
  std::vector<OverlayFile> result;
  for (const auto& [address, contents] : state.overlay.files) {
    if (address.volume != id) continue;
    const auto bytes = contents ? static_cast<std::uint64_t>(contents->size()) : 0;
    const auto records = bytes / cluster + (bytes % cluster != 0 ? 1 : 0);
    require(records <= std::numeric_limits<std::uint64_t>::max() / cluster, ErrorKind::ResourceExhausted, "The diagnostic extent-byte count overflows");
    result.push_back({address.path, records * cluster});
  }
  return result;
}
Value perform(State& state, const GetSwapfileSize& request) { return volume(config(state, request.session), normalizeVolumeId(request.volume)).swapfileSize; }
Value perform(State& state, const CreateSwapfile& request) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Creating a swapfile requires administrator access");
  const auto id = normalizeVolumeId(request.volume);
  (void)volume(state.next, id);  // The native setter opens the target before changing overlay type.
  const auto originalType = state.next.overlayType;
  const auto originalFlags = state.next.overlayFlags;
  changeOverlayType(state, ram, false);
  bool changed = originalType != state.next.overlayType || originalFlags != state.next.overlayFlags;
  for (auto& [volumeId, configured] : state.next.volumes) {
    const auto desired = volumeId == id ? 1u : 0u;
    changed = changed || configured.swapfileSize != desired;
    configured.swapfileSize = desired;
  }
  try {
    changeOverlayType(state, disk, false);
  } catch (ModelFailure& failure) {
    if (changed) failure.effect = Effect::Uncertain;
    throw;
  }
  return std::monostate{};
}
Value perform(State& state, const ResetSettings&) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Resetting UWF settings requires administrator access");
  require(!state.current.filterEnabled, ErrorKind::AccessDenied, "Resetting UWF settings requires UWF disabled in the current session");
  require(state.capturedSettings.has_value(), ErrorKind::Conflict, "No captured UWF configuration is available to restore");
  state.next = *state.capturedSettings;
  state.current.warningThreshold = state.next.warningThreshold;
  state.current.criticalThreshold = state.next.criticalThreshold;
  return std::monostate{};
}
Value perform(State& state, const UpdateWindows&) {
  require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Updating Windows in servicing mode requires administrator access");
  ++state.windowsUpdates;
  return state.windowsUpdateOutcome;
}
Value perform(State& state, const Power& request, const Checkpoint& checkpoint) {
  require(isValidPowerAction(request.action), ErrorKind::InvalidArgument, "Unknown power action");
  if (state.current.filterEnabled) {
    require(controlPresent(state), ErrorKind::Unavailable, "The UWF volume control device is unavailable");
    require(state.runtime.host.administrator, ErrorKind::AccessDenied, "Notifying the active UWF driver for power transition requires an administrator");
    state.runtime.host.shutdownPending = true;
    checkpoint(Fake::FaultTiming::AfterUwfNotification, Effect::Uncertain);
  }
  const auto effect = state.current.filterEnabled ? Effect::Uncertain : Effect::None;
  if (!state.runtime.host.shutdownPrivilegeAvailable.has_value())
    throw ModelFailure{ErrorKind::Unavailable, "The shutdown privilege observation is unavailable", effect};
  if (!*state.runtime.host.shutdownPrivilegeAvailable)
    throw ModelFailure{ErrorKind::AccessDenied, "The caller has no shutdown privilege", effect, static_cast<std::int32_t>(0x80070005u), true};
  checkpoint(Fake::FaultTiming::BeforeOsPowerRequest, effect);
  state.powerRequests.push_back(request.action);
  return std::monostate{};
}

void normalizeConfiguration(Configuration& configuration) {
  std::map<std::string, Fake::VolumeConfiguration> volumes;
  for (auto& [id, configured] : configuration.volumes) {
    const auto normalized = normalizeVolumeId(configured.volume.id.empty() ? id : configured.volume.id);
    configured.volume.id = normalized;
    if (!configured.volume.driveLetter) configured.volume.driveLetter = std::string{};
    volumes.insert_or_assign(normalized, std::move(configured));
  }
  configuration.volumes = std::move(volumes);
}
template <class Data>
void normalizeData(Data& data, const std::uint32_t currentControlSet) {
  decltype(data.files) files;
  for (auto& [address, value] : data.files) files.emplace(fileAddress(address.volume, address.path), std::move(value));
  data.files = std::move(files);
  decltype(data.registry) registry;
  for (auto& [address, value] : data.registry) registry.emplace(registryAddress(address.key, address.valueName, currentControlSet), std::move(value));
  data.registry = std::move(registry);
  decltype(data.directories) directories;
  decltype(data.registryKeys) keys;
  if constexpr (std::is_same_v<Data, Fake::Data>) {
    for (const auto& address : data.directories) directories.insert(fileAddress(address.volume, address.path));
    for (const auto& key : data.registryKeys) keys.insert(registryObjectKey(key, currentControlSet));
    for (const auto& [address, value] : data.registry) {
      static_cast<void>(value);
      keys.insert(address.key);
    }
  } else {
    for (const auto& [address, exists] : data.directories) directories.insert_or_assign(fileAddress(address.volume, address.path), exists);
    for (const auto& [key, exists] : data.registryKeys) keys.insert_or_assign(registryObjectKey(key, currentControlSet), exists);
    for (const auto& [address, value] : data.registry)
      if (value) keys.try_emplace(address.key, true);
  }
  data.directories = std::move(directories);
  data.registryKeys = std::move(keys);
}
State normalized(State state) {
  if (state.runtime.host.systemVolumeId) state.runtime.host.systemVolumeId = normalizeVolumeId(*state.runtime.host.systemVolumeId);
  if (state.runtime.host.windowsDirectory) state.runtime.host.windowsDirectory = filePath(*state.runtime.host.windowsDirectory);
  normalizeConfiguration(state.current);
  normalizeConfiguration(state.next);
  if (state.capturedSettings) normalizeConfiguration(*state.capturedSettings);
  normalizeData(state.durable, state.runtime.host.currentControlSet);
  normalizeData(state.overlay, state.runtime.host.currentControlSet);
  decltype(state.runtime.commits.fileViews) views;
  for (const auto& [id, view] : state.runtime.commits.fileViews) views.insert_or_assign(normalizeVolumeId(id), view);
  state.runtime.commits.fileViews = std::move(views);
  decltype(state.runtime.host.physicalVolumes) physicalVolumes;
  for (const auto& [id, admission] : state.runtime.host.physicalVolumes) physicalVolumes.insert_or_assign(normalizeVolumeId(id), admission);
  state.runtime.host.physicalVolumes = std::move(physicalVolumes);
  decltype(state.runtime.host.fileMaintenancePrefixes) prefixes;
  for (auto& [id, prefix] : state.runtime.host.fileMaintenancePrefixes) prefixes.insert_or_assign(normalizeVolumeId(id), std::move(prefix));
  state.runtime.host.fileMaintenancePrefixes = std::move(prefixes);
  decltype(state.runtime.diagnostics.candidateReports) reports;
  for (auto& [id, report] : state.runtime.diagnostics.candidateReports) reports.insert_or_assign(normalizeVolumeId(id), std::move(report));
  state.runtime.diagnostics.candidateReports = std::move(reports);
  decltype(state.runtime.horm.fullCommitFilters) filters;
  for (auto& [id, outcome] : state.runtime.horm.fullCommitFilters) {
    const auto normalizePaths = [](auto& paths) {
      std::set<std::string> normalizedPaths;
      for (const auto& path : paths) normalizedPaths.insert(filePath(path));
      paths = std::move(normalizedPaths);
    };
    normalizePaths(outcome.completedFilePaths);
    normalizePaths(outcome.indeterminateFilePaths);
    filters.insert_or_assign(normalizeVolumeId(id), std::move(outcome));
  }
  state.runtime.horm.fullCommitFilters = std::move(filters);
  const auto normalizeFileKeys = [](auto& entries) {
    std::decay_t<decltype(entries)> normalizedEntries;
    for (auto& [address, value] : entries) normalizedEntries.insert_or_assign(fileAddress(address.volume, address.path), std::move(value));
    entries = std::move(normalizedEntries);
  };
  normalizeFileKeys(state.partialPersistentFiles);
  normalizeFileKeys(state.fileCommitStages);
  normalizeFileKeys(state.fileDeletions);
  return state;
}
}  // namespace

bool FakeUwfBackend::FileAddressLess::operator()(const FileAddress& left, const FileAddress& right) const {
  if (left.volume != right.volume) return left.volume < right.volume;
  return compareObjectIdentity(left.path, right.path) < 0;
}
bool FakeUwfBackend::RegistryKeyLess::operator()(const std::string& left, const std::string& right) const { return compareObjectIdentity(left, right) < 0; }
bool FakeUwfBackend::RegistryAddressLess::operator()(const RegistryAddress& left, const RegistryAddress& right) const {
  const auto keyOrder = compareObjectIdentity(left.key, right.key);
  return keyOrder != 0 ? keyOrder < 0 : compareObjectIdentity(left.valueName, right.valueName) < 0;
}
FakeUwfBackend::System::System(State initial) : state(normalized(std::move(initial))) {}
bool FakeUwfBackend::System::configuredWithoutDriveLetter(const std::string& id) const {
  const auto current = state.current.volumes.find(normalizeVolumeId(id));
  return current != state.current.volumes.end() && current->second.volume.driveLetter && current->second.volume.driveLetter->empty();
}
Value FakeUwfBackend::System::dispatch(const Request& request, const Checkpoint& checkpoint) {
  return std::visit(
      [this, &checkpoint]<class R>(const R& typed) -> Value {
        if constexpr (hasNoPrimitive<R>) {
          throw std::logic_error("A composed UWF operation reached primitive dispatch");
        } else if constexpr (requires { perform(state, typed, checkpoint); }) {
          return perform(state, typed, checkpoint);
        } else {
          return perform(state, typed);
        }
      },
      request);
}
void FakeUwfBackend::seed(State state) {
  auto candidate = normalized(std::move(state));
  const std::lock_guard lock(m_system->mutex);
  m_system->state = std::move(candidate);
}
FakeUwfBackend::State FakeUwfBackend::snapshot() const {
  const std::lock_guard lock(m_system->mutex);
  return m_system->state;
}
void FakeUwfBackend::observeEnvironment(const std::function<void(const Runtime&, bool, bool)>& observe) const {
  const std::lock_guard lock(m_system->mutex);
  const auto& state = m_system->state;
  observe(state.runtime, state.current.filterEnabled, state.capturedSettings.has_value());
}
void FakeUwfBackend::simulateRestart() {
  const std::lock_guard lock(m_system->mutex);
  const auto reset = m_system->state.runtime.reset.rollbackState;
  const bool keep = m_system->state.current.filterEnabled && m_system->state.next.filterEnabled && persistentDisk(m_system->state.current) &&
                    persistentDisk(m_system->state.next) && (m_system->state.next.overlayFlags & flags::readOnlyMedia) == 0 && reset != clear;
  if (!keep) m_system->state.overlay = {};
  m_system->state.current = m_system->state.next;
  // Driver startup forces RAM overlay in Current when Read-Only Media is active without mutating Next.
  if (m_system->state.current.filterEnabled && (m_system->state.current.overlayFlags & flags::readOnlyMedia) != 0) m_system->state.current.overlayType = ram;
  // Successful fresh-header initialization consumes Clear. Preserve an
  // independently seeded header state 2 instead of normalizing all boots to 0.
  m_system->state.runtime.reset.rollbackState = reset == clear ? preserve : reset;
  // Restart models successful control-device initialization independently of the persistent header state.
  m_system->state.runtime.reset.state = preserve;
  m_system->state.runtime.host.shutdownPending = false;
  m_system->state.runtime.horm.romDisposition = 0;
  m_system->state.runtime.diagnostics.usageOverride.reset();
  m_system->state.runtime.diagnostics.candidateReports.clear();
  if (!m_system->state.current.filterEnabled || m_system->state.current.overlayType != ram || m_system->state.current.overlayFlags != flags::readOnlyMedia)
    m_system->state.runtime.horm.enabled = false;
  ++m_system->state.restarts;
  refreshCommitPending(m_system->state);
}
void FakeUwfBackend::seedFile(std::string id, std::string path, std::string contents, const Storage storage) {
  auto address = fileAddress(std::move(id), std::move(path));
  const std::lock_guard lock(m_system->mutex);
  if (storage == Storage::Durable) {
    m_system->state.partialPersistentFiles.erase(address);
    m_system->state.durable.files.insert_or_assign(std::move(address), std::move(contents));
  } else
    m_system->state.overlay.files.insert_or_assign(std::move(address), std::move(contents));
  m_system->state.runtime.diagnostics.usageOverride.reset();
  refreshCommitPending(m_system->state);
}
void FakeUwfBackend::seedDirectory(std::string id, std::string path, const Storage storage) {
  const auto address = fileAddress(std::move(id), std::move(path));
  const std::lock_guard lock(m_system->mutex);
  if (storage == Storage::Durable)
    m_system->state.durable.directories.insert(address);
  else
    m_system->state.overlay.directories.insert_or_assign(address, true);
}
void FakeUwfBackend::seedRegistryKey(std::string key, const Storage storage) {
  const std::lock_guard lock(m_system->mutex);
  key = registryObjectKey(key, m_system->state.runtime.host.currentControlSet);
  if (storage == Storage::Durable)
    m_system->state.durable.registryKeys.insert(key);
  else
    m_system->state.overlay.registryKeys.insert_or_assign(key, true);
}
void FakeUwfBackend::seedRegistryValue(std::string key, std::string name, std::string contents, const Storage storage) {
  const std::lock_guard lock(m_system->mutex);
  auto address = registryAddress(std::move(key), std::move(name), m_system->state.runtime.host.currentControlSet);
  if (storage == Storage::Durable)
    m_system->state.durable.registryKeys.insert(address.key);
  else
    m_system->state.overlay.registryKeys.insert_or_assign(address.key, true);
  if (storage == Storage::Durable)
    m_system->state.durable.registry.insert_or_assign(std::move(address), std::move(contents));
  else
    m_system->state.overlay.registry.insert_or_assign(std::move(address), std::move(contents));
  m_system->state.runtime.diagnostics.usageOverride.reset();
}
void FakeUwfBackend::writeFile(std::string id, std::string path, std::string contents) {
  const auto address = fileAddress(std::move(id), std::move(path));
  const std::lock_guard lock(m_system->mutex);
  applyFileWrite(m_system->state, address, std::move(contents));
}
void FakeUwfBackend::deleteFile(std::string id, std::string path) {
  const auto address = fileAddress(std::move(id), std::move(path));
  const std::lock_guard lock(m_system->mutex);
  applyFileWrite(m_system->state, address, {});
}
void FakeUwfBackend::createRegistryKey(std::string key) {
  const std::lock_guard lock(m_system->mutex);
  key = registryObjectKey(key, m_system->state.runtime.host.currentControlSet);
  if (uwf::simulation::visibleRegistryKey(m_system->state, key)) return;
  if (protectedRegistry(m_system->state, {key, {}}))
    m_system->state.overlay.registryKeys.insert_or_assign(key, true);
  else {
    m_system->state.durable.registryKeys.insert(key);
    m_system->state.overlay.registryKeys.erase(key);
  }
}
void FakeUwfBackend::writeRegistryValue(std::string key, std::string name, std::string contents) {
  const std::lock_guard lock(m_system->mutex);
  const auto address = registryAddress(std::move(key), std::move(name), m_system->state.runtime.host.currentControlSet);
  applyRegistryWrite(m_system->state, address, std::move(contents));
}
void FakeUwfBackend::deleteRegistryValue(std::string key, std::string name) {
  const std::lock_guard lock(m_system->mutex);
  const auto address = registryAddress(std::move(key), std::move(name), m_system->state.runtime.host.currentControlSet);
  applyRegistryWrite(m_system->state, address, {});
}
void FakeUwfBackend::deleteRegistryKey(std::string key) {
  const std::lock_guard lock(m_system->mutex);
  key = registryObjectKey(key, m_system->state.runtime.host.currentControlSet);
  const auto child = [&](const auto& candidate) {
    return !sameObjectIdentity(candidate, key) && objectWithin(candidate, key) && uwf::simulation::visibleRegistryKey(m_system->state, candidate);
  };
  if (std::ranges::any_of(m_system->state.durable.registryKeys, child) ||
      std::ranges::any_of(m_system->state.overlay.registryKeys, [&](const auto& item) { return child(item.first); }))
    throw std::invalid_argument("Registry key deletion is nonrecursive");
  std::set<RegistryAddress, RegistryAddressLess> addresses;
  for (const auto& [address, contents] : m_system->state.durable.registry) {
    static_cast<void>(contents);
    if (sameObjectIdentity(address.key, key)) addresses.insert(address);
  }
  for (const auto& [address, contents] : m_system->state.overlay.registry) {
    static_cast<void>(contents);
    if (sameObjectIdentity(address.key, key)) addresses.insert(address);
  }
  const bool redirected = protectedRegistry(m_system->state, registryAddress(key, {}, m_system->state.runtime.host.currentControlSet));
  for (const auto& address : addresses) applyRegistryWrite(m_system->state, address, {});
  if (redirected)
    m_system->state.overlay.registryKeys.insert_or_assign(key, false);
  else {
    m_system->state.durable.registryKeys.erase(key);
    m_system->state.overlay.registryKeys.erase(key);
  }
}
std::optional<std::string> FakeUwfBackend::readFile(std::string id, std::string path, const Storage storage) const {
  const auto address = fileAddress(std::move(id), std::move(path));
  const std::lock_guard lock(m_system->mutex);
  if (storage == Storage::Durable && m_system->state.partialPersistentFiles.contains(address))
    throw std::logic_error("Persistent file bytes are indeterminate; inspect partialPersistentFiles instead of inventing an exact value");
  return storage == Storage::Durable ? lookup(m_system->state.durable.files, address) : lookup(m_system->state.overlay.files, address);
}
std::optional<std::string> FakeUwfBackend::readRegistryValue(std::string key, std::string name, const Storage storage) const {
  const std::lock_guard lock(m_system->mutex);
  const auto address = registryAddress(std::move(key), std::move(name), m_system->state.runtime.host.currentControlSet);
  return storage == Storage::Durable ? lookup(m_system->state.durable.registry, address) : lookup(m_system->state.overlay.registry, address);
}
std::optional<std::string> FakeUwfBackend::visibleFile(std::string id, std::string path) const {
  const auto address = fileAddress(std::move(id), std::move(path));
  const std::lock_guard lock(m_system->mutex);
  if (!m_system->state.overlay.files.contains(address) && m_system->state.partialPersistentFiles.contains(address))
    throw std::logic_error("The visible persistent file bytes are indeterminate");
  return visible(m_system->state.durable.files, m_system->state.overlay.files, address);
}
bool FakeUwfBackend::visibleDirectory(std::string id, std::string path) const {
  const std::lock_guard lock(m_system->mutex);
  return isVisibleDirectory(m_system->state, fileAddress(std::move(id), std::move(path)));
}
bool FakeUwfBackend::visibleRegistryKey(std::string key) const {
  const std::lock_guard lock(m_system->mutex);
  return uwf::simulation::visibleRegistryKey(m_system->state, registryObjectKey(key, m_system->state.runtime.host.currentControlSet));
}
FakeUwfBackend::RegistryContents FakeUwfBackend::visibleRegistryContents(std::string key) const {
  const std::lock_guard lock(m_system->mutex);
  const auto& state = m_system->state;
  key = registryObjectKey(key, state.runtime.host.currentControlSet);
  RegistryContents result;
  const auto child = [&](const std::string& path, bool present) {
    const auto separator = path.rfind('\\');
    if (separator == std::string::npos || !sameObjectIdentity(std::string_view(path).substr(0, separator), key)) return;
    const auto name = path.substr(separator + 1);
    if (present)
      result.subkeys.insert(name);
    else
      result.subkeys.erase(name);
  };
  for (const auto& path : state.durable.registryKeys) child(path, true);
  for (const auto& [path, present] : state.overlay.registryKeys) child(path, present);
  for (const auto& [address, data] : state.durable.registry)
    if (sameObjectIdentity(address.key, key)) result.values.emplace(address.valueName, data);
  for (const auto& [address, data] : state.overlay.registry) {
    if (!sameObjectIdentity(address.key, key)) continue;
    if (data)
      result.values.insert_or_assign(address.valueName, *data);
    else
      result.values.erase(address.valueName);
  }
  return result;
}
std::optional<std::string> FakeUwfBackend::visibleRegistryValue(std::string key, std::string name) const {
  const std::lock_guard lock(m_system->mutex);
  const auto address = registryAddress(std::move(key), std::move(name), m_system->state.runtime.host.currentControlSet);
  return visible(m_system->state.durable.registry, m_system->state.overlay.registry, address);
}
}  // namespace uwf::simulation
