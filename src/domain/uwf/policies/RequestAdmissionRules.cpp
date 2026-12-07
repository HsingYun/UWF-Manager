// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "domain/uwf/policies/RequestAdmissionRules.h"

#include <type_traits>
#include <utility>

#include "domain/uwf/model/OverlayType.h"
#include "domain/uwf/policies/CommitPolicy.h"
#include "domain/uwf/policies/CompatPolicies.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/UwfConstraints.h"
#include "foundation/paths/DriveLetter.h"
#include "foundation/text/Utf8.h"

namespace uwf::compat {
namespace {
template <class T>
bool is(const std::optional<T>& fact, const T value) {
  return fact && *fact == value;
}
bool yes(const std::optional<bool> value) { return value && *value; }
bool no(const std::optional<bool> value) { return value && !*value; }
struct Admission {
  std::optional<Reject> failure;
  void add(const bool proven, const RuleId rule, const ErrorKind kind, const char* reason) {
    if (proven && !failure) failure = Reject{rule, kind, reason};
  }
  void authorize(const UwfStateFacts& state, const bool allowHorm = false) {
    add(is(state.administrator, false), RuleId::AdministratorRequired, ErrorKind::AccessDenied, "This UWF operation requires an administrator");
    add(!allowHorm && is(state.runtime.horm, true), RuleId::HormBlocksConfiguration, ErrorKind::AccessDenied,
        "This UWF configuration operation is unavailable while HORM is enabled");
  }
  void offline(const UwfStateFacts& state) {
    if (!failure) failure = offlineConfigurationFailure(state);
  }
  void control(const UwfStateFacts& state) {
    add(is(state.runtime.controlDevicePresent, false), RuleId::ControlDeviceRequired, ErrorKind::Unavailable, "The required UWF control device is unavailable");
  }
  void filterTransition(const UwfStateFacts& state) {
    // The primitive validates Next's overlay type after its runtime transition.
    // A late failure can leave the disposition changed.
    if (is(state.current.filterEnabled, true)) {
      control(state);
      add(yes(state.current.overlayFlags.hasAny(flags::readOnlyMedia)) && no(state.runtime.romDisposition.equals(0)) &&
              no(state.runtime.romDisposition.hasAny(disposition::filterChange | disposition::fullCommit)),
          RuleId::FilterDispositionConflict, ErrorKind::Conflict, "The ROM disposition does not permit a filter change");
    }
  }
  std::optional<Reject> finish(const Request& request, const UwfStateFacts& facts) {
    if (const auto write = configurationWrite(request)) {
      const auto restriction = core::configurationWriteRestriction(configurationModeState(facts), *write);
      add(restriction == core::ConfigurationWriteRestriction::HormActive, RuleId::HormBlocksConfiguration, ErrorKind::AccessDenied,
          core::configurationWriteReason(restriction));
      add(core::isRomConfigurationRestriction(restriction), RuleId::RomConfigurationNotPersistent, ErrorKind::AccessDenied,
          core::configurationWriteReason(restriction));
    }
    return std::move(failure);
  }
};
const VolumeStateFacts& volume(const SessionStateFacts& session, const std::string& id) {
  static const VolumeStateFacts unknown;
  const auto* entry = findVolumeFacts(session, id);
  return entry ? *entry : unknown;
}
const TargetStateFacts& target(const UwfStateFacts& state, const std::string& id) {
  static const TargetStateFacts unknown;
  const auto entry = state.targets.find(normalizeVolumeId(id));
  return entry == state.targets.end() ? unknown : entry->second;
}
const VolumeAdmission* eligibility(const UwfStateFacts& state, const std::string& id) {
  const auto& observed = target(state, id).volumeEligibility;
  // Eligibility includes fixed media. An inconsistent observation supplies no
  // compatible physical state from which to infer a business failure.
  return observed && (observed->fixedMedia || !observed->protectionEligible) ? &*observed : nullptr;
}
void maintenance(Admission& out, const UwfStateFacts& state, const std::optional<std::string>& id, const bool deletion, const std::string_view targetPath = {},
                 const std::optional<bool> persistentFileViewReady = {}) {
  std::optional<bool> protection;
  if (id) {
    protection = volumeProtection(state.current, *id);
  } else if (state.systemVolumeId) {
    if (const auto systemId = parseVolumeId(*state.systemVolumeId)) protection = volumeProtection(state.current, *systemId);
  }
  const std::optional<bool> excluded =
      id ? fileManagementExcluded(volume(state.current, *id), targetPath) : registryManagementExcluded(state.current, targetPath);
  if (deletion) {
    out.add(is(state.current.filterEnabled, false) || is(protection, false), RuleId::MaintenanceNeedsProtection, ErrorKind::Conflict,
            "UWF persistent deletion requires an active protected Current target");
    out.add(is(excluded, true), RuleId::ExcludedTargetDeletion, ErrorKind::Conflict,
            "UWF persistent deletion cannot run on a target covered by a current-session exclusion");
  }
  const bool activeProtected = is(state.current.filterEnabled, true) && is(protection, true);
  if (activeProtected && is(excluded, false)) {
    out.add(is(state.administrator, false), RuleId::AdministratorRequired, ErrorKind::AccessDenied, "Active UWF commit requires an administrator");
  }
  if (deletion || activeProtected) {
    const auto commitState = individualCommitState(state);
    const auto restriction = core::individualCommitRestriction(true, true, commitState, activeProtected ? persistentFileViewReady : std::nullopt);
    if (restriction == core::IndividualCommitRestriction::None) return;
    // Under FullCommit, registry deletion deletes directly from the live hive
    // without loading a persistent overlay hive.
    if (!id && restriction == core::IndividualCommitRestriction::ReadOnlyMediaActive && commitState.fullCommitActive()) return;
    // An ordinary file commit may complete in management before the driver is
    // needed. A deletion with unknown exclusions also fails before the backing-view check if excluded.
    if (id && (!deletion || restriction == core::IndividualCommitRestriction::PersistentViewUnavailable) && !is(excluded, false)) return;
    out.add(restriction == core::IndividualCommitRestriction::HormActive, RuleId::HormBlocksMaintenance, ErrorKind::AccessDenied,
            "Individual UWF maintenance is unavailable while HORM is enabled");
    out.add(restriction == core::IndividualCommitRestriction::ReadOnlyMediaActive, RuleId::RomBlocksMaintenance, ErrorKind::AccessDenied,
            "Individual UWF maintenance is unavailable in the loaded Read-Only Media overlay");
    out.add(restriction == core::IndividualCommitRestriction::PersistentViewUnavailable, RuleId::PersistentFileViewUnavailable, ErrorKind::Unavailable,
            "The shared persistent file view is not ready");
  }
}
void fileMaintenance(Admission& out, const Request& request, const UwfStateFacts& state, const std::string& id, const std::string& path, const bool deletion) {
  out.add(volumePresence(state.current, id) == false, RuleId::MissingCurrentVolume, ErrorKind::NotFound,
          "The file target volume is not configured for the current session");
  const auto canonicalId = normalizeVolumeId(id);
  const auto& facts = target(state, canonicalId);
  const auto* file = matchingFileObservation(state, request, canonicalId);
  const bool observed = file && file->kind >= FileMaintenanceKind::Missing && file->kind <= FileMaintenanceKind::NonemptyDirectory;
  const auto& current = volume(state.current, canonicalId);
  // An empty configured DriveLetter prevents reliable file target resolution
  // for ordinary file commits.
  out.add(!deletion && current.driveLetter && current.driveLetter->empty(), RuleId::FileCommitRequiresDriveLetter, ErrorKind::Unsupported,
          "Individual file commit requires a configured Current drive letter");
  std::optional<std::size_t> length;
  if (observed) {
    length = file->fullPathUtf16Units;
  } else {
    const auto pathUnits = utf8ToUtf16(path)->size();
    if (const auto& prefix = current.driveLetter; prefix && drive::isDriveLetter(*prefix)) {
      length = prefix->size() + pathUnits;
    } else if (deletion && current.driveLetter && current.driveLetter->empty() && facts.physicalDriveLetters && facts.physicalDriveLetters->empty()) {
      // Unmounted GUID-only deletion formats \\?\Volume{guid} (48 UTF-16 units) before the relative path.
      length = limits::volumeGuidFilePrefixUnits + pathUnits;
    }
  }
  out.add(length && !core::fitsFileCommitPathBuffer(*length), RuleId::FileTargetTooLong, ErrorKind::InvalidArgument,
          "The complete file target exceeds the management path buffer");
  if (observed) {
    const bool directory = file->kind == FileMaintenanceKind::EmptyDirectory || file->kind == FileMaintenanceKind::NonemptyDirectory;
    if (!deletion) {
      out.add(file->kind == FileMaintenanceKind::Missing, RuleId::MissingFileTarget, ErrorKind::NotFound, "The exact file maintenance target is missing");
      out.add(directory, RuleId::InvalidFileTargetKind, ErrorKind::InvalidArgument, "Ordinary file commit requires a file target");
      out.add(file->reserved, RuleId::ReservedFileTarget, ErrorKind::InvalidArgument, "The exact file maintenance target is reserved by UWF");
    } else {
      // ValidateFileNameToBeCommitted(true) returns 3 for directories before checking
      // CanFileBeCommitted, and never checks existence in management; the driver probes
      // existence only after management protection/exclusion and driver privilege/ROM/view gates.
      out.add(!directory && file->reserved, RuleId::ReservedFileTarget, ErrorKind::InvalidArgument, "The exact file maintenance target is reserved by UWF");
    }
  }
  maintenance(out, state, canonicalId, deletion, path, facts.persistentFileViewReady);
  if (deletion && observed) {
    out.add(file->kind == FileMaintenanceKind::Missing, RuleId::MissingFileTarget, ErrorKind::NotFound, "The exact file maintenance target is missing");
    out.add(file->kind == FileMaintenanceKind::NonemptyDirectory, RuleId::NonemptyDirectory, ErrorKind::Conflict,
            "Persistent directory deletion requires an empty directory");
  }
}
void servicingTransition(Admission& out, const UwfStateFacts& state, const bool enabled) {
  // The reset precedes the Next servicing write. With no control device it selects a fallback by Next overlay type.
  const auto& type = state.next.overlayType;
  out.add(is(state.runtime.controlDevicePresent, false) && type && core::overlayTypeFromValue(*type) == core::OverlayType::Unknown,
          RuleId::InvalidStoredOverlayType, ErrorKind::Protocol, "The servicing reset cannot use the unrecognized Next overlay type");
  const auto& status = state.runtime.servicingStatus;
  if (!status) return;
  out.add(*status == servicingStatus::completed || *status > servicingStatus::failed, RuleId::InvalidServicingStatus, ErrorKind::Conflict,
          "The servicing runtime status does not permit this transition");
  const bool enter = enabled && (*status == servicingStatus::notStarted || *status == servicingStatus::failed);
  const bool exit = isServicingExit(enabled, *status);
  const auto saved = state.runtime.savedServicingFilter;
  out.add(exit && saved == SavedFilterState::Absent, RuleId::MissingServicingRestoreState, ErrorKind::Conflict,
          "The servicing transition cannot restore a missing saved filter state");
  if (enter || (exit && saved == SavedFilterState::Enabled)) out.filterTransition(state);
}
std::optional<Reject> configurationSetterFailure(const SetBoolean& operation, const UwfStateFacts& facts) {
  Admission out;
  switch (operation.property) {
    case BooleanProperty::FilterEnabled:
      out.authorize(facts);
      if (facts.next.filterEnabled && *facts.next.filterEnabled != operation.value) out.filterTransition(facts);
      break;
    case BooleanProperty::HormEnabled:
      out.authorize(facts, true);
      // HORM changes require an available UWF control device before same-value
      // checks, because a missing device can trigger an unintended inverted rollback.
      out.control(facts);
      if (facts.runtime.horm && *facts.runtime.horm != operation.value) {
        if (operation.value) {
          out.add(is(facts.runtime.hiberFile, false), RuleId::HormEnableNeedsHiberFile, ErrorKind::Conflict,
                  "Enabling HORM requires an existing hibernation file");
          out.add(is(facts.current.filterEnabled, false), RuleId::HormEnableNeedsCurrentFilter, ErrorKind::Conflict,
                  "Enabling HORM requires an active UWF filter");
          out.add(facts.current.overlayType && core::overlayTypeFromValue(*facts.current.overlayType) != core::OverlayType::RAM, RuleId::HormEnableNeedsRam,
                  ErrorKind::Conflict, "Enabling HORM requires a loaded RAM overlay");
          out.add(no(facts.current.overlayFlags.equals(flags::readOnlyMedia)), RuleId::HormEnableNeedsRomFlags, ErrorKind::Conflict,
                  "Enabling HORM requires exactly the loaded Read-Only Media overlay flags");
          out.add(is(facts.runtime.hormVolumesProtected, false), RuleId::HormEnableNeedsProtectedVolumes, ErrorKind::Conflict,
                  "Enabling HORM requires protection of every eligible mounted fixed volume");
          out.add(no(facts.runtime.romDisposition.equals(0)) || individualCommitState(facts).fullCommitActive(), RuleId::HormDispositionConflict,
                  ErrorKind::Conflict, "Enabling HORM requires an idle ROM disposition");
        } else {
          out.add(no(facts.current.overlayFlags.hasAny(flags::readOnlyMedia)), RuleId::HormDisableNeedsRomFlag, ErrorKind::Conflict,
                  "Disabling HORM requires the loaded Read-Only Media overlay flag");
        }
      }
      break;
    case BooleanProperty::ServicingEnabled:
      out.authorize(facts);
      servicingTransition(out, facts, operation.value);
      break;
    case BooleanProperty::OverlayCommit: {
      out.add(is(facts.administrator, false), RuleId::AdministratorRequired, ErrorKind::AccessDenied, "This UWF operation requires an administrator");
      const auto rom = facts.current.overlayFlags.hasAny(flags::readOnlyMedia);
      const auto committed = individualCommitState(facts).fullCommit;
      out.add(is(facts.current.filterEnabled, false), RuleId::FullCommitNeedsCurrentFilter, ErrorKind::Conflict,
              "FullCommit requires UWF enabled in the current session");
      out.add(yes(rom) && no(facts.runtime.romDisposition.equals(0)) && no(committed), RuleId::FullCommitDispositionConflict, ErrorKind::Conflict,
              "FullCommit requires an idle or already committed ROM disposition");
      if (no(committed)) out.control(facts);
      break;
    }
    case BooleanProperty::PersistDomainSecretKey:
    case BooleanProperty::PersistTscal:
      out.authorize(facts);
      break;
    case BooleanProperty::ShutdownPending:
    case BooleanProperty::RegistryChangesAlwaysPersisted:
    case BooleanProperty::Count:
      break;
  }
  return out.finish(operation, facts);
}
std::optional<Reject> configurationSetterFailure(const SetNumber& operation, const UwfStateFacts& facts) {
  Admission out;
  out.authorize(facts);
  switch (operation.property) {
    case NumberProperty::OverlayType:
    case NumberProperty::MaximumOverlaySize: {
      const auto& existing = operation.property == NumberProperty::OverlayType ? facts.next.overlayType : facts.next.maximumOverlaySize;
      if (!is(existing, operation.value)) {
        out.offline(facts);
        const auto type = operation.property == NumberProperty::OverlayType ? std::optional{operation.value} : facts.next.overlayType;
        const auto size = operation.property == NumberProperty::MaximumOverlaySize ? std::optional{operation.value} : facts.next.maximumOverlaySize;
        out.add(type && size && !core::validOverlayTarget(core::overlayTypeFromValue(*type), *size), RuleId::IncompatibleOverlayConfiguration,
                ErrorKind::InvalidArgument, "The overlay type and maximum size are incompatible");
      }
      break;
    }
    case NumberProperty::ResetPersistentState: {
      const auto currentType = core::overlayTypeFromValue(facts.current.overlayType);
      out.add(is(facts.current.filterEnabled, false), RuleId::ResetNeedsCurrentFilter, ErrorKind::AccessDenied,
              "Resetting the persistent overlay requires an active filter");
      out.add(facts.current.overlayType && currentType != core::OverlayType::Disk, RuleId::ResetNeedsDisk,
              currentType == core::OverlayType::RAM ? ErrorKind::AccessDenied : ErrorKind::Protocol,
              "Resetting the persistent overlay requires a loaded disk overlay");
      out.add(no(facts.current.overlayFlags.hasAny(flags::persistent)), RuleId::ResetNeedsPersistence, ErrorKind::AccessDenied,
              "Resetting the persistent overlay requires loaded Persistent flags");
      out.control(facts);
      out.add(operation.value == static_cast<std::uint32_t>(ResetMode::Saved) && facts.current.savedMode && *facts.current.savedMode > 1,
              RuleId::InvalidSavedResetMode, ErrorKind::InvalidArgument, "The current saved reset mode cannot be executed by this UWF profile");
      break;
    }
    case NumberProperty::ResetPersistentStateSavedMode:
    case NumberProperty::WarningThreshold:
    case NumberProperty::CriticalThreshold:
    case NumberProperty::OverlayFlags:
    case NumberProperty::Count:
      break;
  }
  return out.finish(operation, facts);
}
}  // namespace

Failure writeBlockedByRefreshFailure(const Failure& refreshFailure) {
  return {ErrorKind::Unavailable, Effect::None, "The global UWF state refresh failed; refresh it before another write: " + refreshFailure.message,
          refreshFailure.diagnostics};
}
std::optional<Reject> offlineConfigurationFailure(const UwfStateFacts& facts) {
  if (facts.current.filterEnabled != true) return {};
  return Reject{RuleId::CurrentFilterMustBeOff, ErrorKind::AccessDenied, "This UWF operation requires UWF disabled in the current session"};
}

std::optional<Reject> requestAdmissionFailure(const Request& request, const UwfStateFacts& facts) {
  if (const auto failure = requestInputFailure(request)) return Reject{RuleId::InvalidRequest, failure->kind, failure->message};
  if (const auto* number = std::get_if<SetNumber>(&request); number && number->property == NumberProperty::OverlayFlags)
    return Reject{RuleId::InvalidRequest, ErrorKind::Unsupported, "Change one overlay option instead of writing raw flags"};
  return std::visit(
      [&](const auto& operation) -> std::optional<Reject> {
        using R = std::decay_t<decltype(operation)>;
        Admission out;
        if constexpr (std::is_same_v<R, SetBoolean> || std::is_same_v<R, SetNumber>) {
          return configurationSetterFailure(operation, facts);
        } else if constexpr (std::is_same_v<R, SetOverlayOption>) {
          if (operation.option != OverlayOption::ReadOnlyMedia)
            out.authorize(facts);
          else
            out.add(is(facts.administrator, false), RuleId::AdministratorRequired, ErrorKind::AccessDenied, "This UWF operation requires an administrator");
          out.offline(facts);
        } else if constexpr (std::is_same_v<R, CreateSwapfile>) {
          out.authorize(facts);
          out.offline(facts);
          out.add(facts.next.maximumOverlaySize && (*facts.next.maximumOverlaySize == 0 || *facts.next.maximumOverlaySize > core::kDiskOverlayMaxSizeMb),
                  RuleId::IncompatibleOverlayConfiguration, ErrorKind::InvalidArgument,
                  "The next-session overlay capacity is incompatible with disk swapfile storage");
        } else if constexpr (std::is_same_v<R, ResetSettings>) {
          out.authorize(facts);
          out.offline(facts);
          out.add(is(facts.capturedSettingsAvailable, false), RuleId::CapturedDefaultsRequired, ErrorKind::Conflict,
                  "The captured UWF defaults are unavailable");
        } else if constexpr (std::is_same_v<R, AddVolume>) {
          out.authorize(facts);
          const auto* physical = eligibility(facts, operation.volume);
          out.add(volumePresence(facts.next, operation.volume) == true, RuleId::ExistingNextVolume, ErrorKind::Conflict,
                  "The UWF volume is already configured for the next session");
          out.add(physical && !physical->protectionEligible, RuleId::IneligibleVolume, ErrorKind::Conflict,
                  "The physical volume cannot be registered with UWF");
        } else if constexpr (std::is_same_v<R, RemoveVolume>) {
          out.authorize(facts);
          out.add(volumePresence(facts.next, operation.volume) == false, RuleId::MissingNextVolume, ErrorKind::NotFound,
                  "The UWF volume is not configured for the next session");
        } else if constexpr (std::is_same_v<R, ProtectAll> || std::is_same_v<R, UnprotectAll>) {
          out.authorize(facts);
        } else if constexpr (std::is_same_v<R, SetVolume>) {
          const auto& next = volume(facts.next, operation.volume);
          if (operation.property == VolumeProperty::Protected) {
            out.authorize(facts);
            const auto present = volumePresence(facts.next, operation.volume);
            // On creation, AddVolume checks eligibility before configuration persistence.
            if (requiredVolumeRegistration(operation, present)) return out.failure;
            out.add(!operation.value && present == false, RuleId::MissingNextVolume, ErrorKind::NotFound,
                    "The UWF volume is not configured for the next session");
          } else {
            out.authorize(facts);
            out.add(volumePresence(facts.next, operation.volume) == false, RuleId::MissingNextVolume, ErrorKind::NotFound,
                    "The UWF volume is not configured for the next session");
            if (is(next.bindByDriveLetter, !operation.value)) {
              const auto& physical = target(facts, operation.volume).volumeEligibility;
              out.add(physical && !physical->fixedMedia, RuleId::FixedMediaRequired, ErrorKind::Conflict, "Volume binding requires fixed media");
            }
          }
        } else if constexpr (std::is_same_v<R, EditFileExclusion> || std::is_same_v<R, EditRegistryExclusion>) {
          out.authorize(facts);
          if constexpr (std::is_same_v<R, EditFileExclusion>)
            out.add(volumePresence(facts.next, operation.volume) == false, RuleId::MissingNextVolume, ErrorKind::NotFound,
                    "Editing file exclusions requires a configured next-session UWF volume");
        } else if constexpr (std::is_same_v<R, CommitFile> || std::is_same_v<R, CommitFileDeletion>) {
          constexpr bool deletion = std::is_same_v<R, CommitFileDeletion>;
          fileMaintenance(out, request, facts, operation.volume, operation.path, deletion);
        } else if constexpr (std::is_same_v<R, CommitRegistry>) {
          // Ordinary registry value commits also consult the private UWF-specific
          // exclusion list. Only the provider can establish that a driver copy is needed.
        } else if constexpr (std::is_same_v<R, CommitRegistryDeletion>) {
          maintenance(out, facts, std::nullopt, true, operation.key);
        } else if constexpr (std::is_same_v<R, GetOverlayFiles>) {
          out.add(is(facts.administrator, false), RuleId::AdministratorRequired, ErrorKind::AccessDenied, "This UWF operation requires an administrator");
          out.add(is(facts.current.filterEnabled, false), RuleId::OverlayEnumerationNeedsCurrentFilter, ErrorKind::NotFound,
                  "Overlay file enumeration requires an active Current filter");
          const auto& current = volume(facts.current, operation.volume);
          out.add(volumePresence(facts.current, operation.volume) == false, RuleId::MissingCurrentVolume, ErrorKind::NotFound,
                  "The target volume is not configured for the current session");
          out.add(is(current.protectedVolume, false), RuleId::OverlayEnumerationNeedsProtection, ErrorKind::NotFound,
                  "Overlay file enumeration requires a protected Current volume");
        } else if constexpr (std::is_same_v<R, Power>) {
          if (is(facts.current.filterEnabled, true)) {
            out.control(facts);
            // Notifying the active UWF control device for power transitions requires
            // administrator privileges.
            out.add(is(facts.administrator, false), RuleId::AdministratorRequired, ErrorKind::AccessDenied,
                    "Notifying the active UWF driver for power transition requires an administrator");
          }
          out.add(is(facts.runtime.shutdownPrivilegeAvailable, false), RuleId::ShutdownPrivilegeRequired, ErrorKind::AccessDenied,
                  "The caller has no shutdown privilege");
        } else if constexpr (std::is_same_v<R, GetVolume> || std::is_same_v<R, GetVolumeProperty> || std::is_same_v<R, GetFileExclusions> ||
                             std::is_same_v<R, FindFileExclusion> || std::is_same_v<R, GetSwapfileSize>) {
          const auto& selected = operation.session == Session::Current ? facts.current : facts.next;
          out.add(volumePresence(selected, operation.volume) == false,
                  operation.session == Session::Current ? RuleId::MissingCurrentVolume : RuleId::MissingNextVolume, ErrorKind::NotFound,
                  "The target UWF volume is not configured for the selected session");
        } else if constexpr (std::is_same_v<R, UpdateWindows>) {
          // UWF servicing updates require administrator privileges and are blocked
          // while HORM is active.
          out.authorize(facts);
        } else if constexpr (std::is_same_v<R, GetBoolean> || std::is_same_v<R, GetNumber> || std::is_same_v<R, GetOverlayUsage> ||
                             std::is_same_v<R, GetVolumes> || std::is_same_v<R, GetRegistryExclusions> || std::is_same_v<R, FindRegistryExclusion> ||
                             std::is_same_v<R, GetAllProtected> || std::is_same_v<R, GetAllUnprotected>) {
          return {};
        } else
          static_assert(!sizeof(R), "Every public request must define its execution admission");
        return out.finish(request, facts);
      },
      request);
}
namespace {
std::string ruleName(const RuleId rule) {
  switch (rule) {
#define UWF_RULE_NAME(name) \
  case RuleId::name:        \
    return #name
    UWF_RULE_NAME(InvalidRequest);
    UWF_RULE_NAME(AdministratorRequired);
    UWF_RULE_NAME(HormBlocksConfiguration);
    UWF_RULE_NAME(CurrentFilterMustBeOff);
    UWF_RULE_NAME(FullCommitNeedsCurrentFilter);
    UWF_RULE_NAME(FullCommitDispositionConflict);
    UWF_RULE_NAME(HormEnableNeedsCurrentFilter);
    UWF_RULE_NAME(HormEnableNeedsRam);
    UWF_RULE_NAME(HormEnableNeedsRomFlags);
    UWF_RULE_NAME(HormDisableNeedsRomFlag);
    UWF_RULE_NAME(HormEnableNeedsHiberFile);
    UWF_RULE_NAME(HormEnableNeedsProtectedVolumes);
    UWF_RULE_NAME(HormDispositionConflict);
    UWF_RULE_NAME(ControlDeviceRequired);
    UWF_RULE_NAME(ShutdownPrivilegeRequired);
    UWF_RULE_NAME(FilterDispositionConflict);
    UWF_RULE_NAME(IncompatibleOverlayConfiguration);
    UWF_RULE_NAME(ResetNeedsCurrentFilter);
    UWF_RULE_NAME(ResetNeedsDisk);
    UWF_RULE_NAME(ResetNeedsPersistence);
    UWF_RULE_NAME(InvalidSavedResetMode);
    UWF_RULE_NAME(CapturedDefaultsRequired);
    UWF_RULE_NAME(ExistingNextVolume);
    UWF_RULE_NAME(MissingNextVolume);
    UWF_RULE_NAME(MissingCurrentVolume);
    UWF_RULE_NAME(IneligibleVolume);
    UWF_RULE_NAME(FixedMediaRequired);
    UWF_RULE_NAME(MaintenanceNeedsProtection);
    UWF_RULE_NAME(ExcludedTargetDeletion);
    UWF_RULE_NAME(HormBlocksMaintenance);
    UWF_RULE_NAME(RomBlocksMaintenance);
    UWF_RULE_NAME(PersistentFileViewUnavailable);
    UWF_RULE_NAME(OverlayEnumerationNeedsCurrentFilter);
    UWF_RULE_NAME(OverlayEnumerationNeedsProtection);
    UWF_RULE_NAME(InvalidServicingStatus);
    UWF_RULE_NAME(MissingServicingRestoreState);
    UWF_RULE_NAME(FileTargetTooLong);
    UWF_RULE_NAME(ReservedFileTarget);
    UWF_RULE_NAME(MissingFileTarget);
    UWF_RULE_NAME(FileCommitRequiresDriveLetter);
    UWF_RULE_NAME(InvalidFileTargetKind);
    UWF_RULE_NAME(NonemptyDirectory);
    UWF_RULE_NAME(ServicingStatusRequired);
    UWF_RULE_NAME(InvalidStoredOverlayType);
    UWF_RULE_NAME(RomConfigurationNotPersistent);
#undef UWF_RULE_NAME
  }
  return "InvalidRule";
}
}  // namespace
Failure Reject::failure() const { return {kind, Effect::None, reason, {{"UwfAdmission", ruleName(rule), 0, reason}}}; }
Reject missingServicingStatus() { return {RuleId::ServicingStatusRequired, ErrorKind::Unavailable, "The shared UWF state has no servicing runtime status"}; }
}  // namespace uwf::compat
