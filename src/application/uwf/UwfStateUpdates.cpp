// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/uwf/UwfStateUpdates.h"

#include <algorithm>
#include <optional>
#include <type_traits>
#include <utility>

#include "domain/uwf/model/OverlayType.h"
#include "domain/uwf/policies/OverlayPolicy.h"
#include "foundation/text/StringUtil.h"

namespace uwf::app {
namespace {
using namespace compat;
SessionStateFacts& session(UwfStateFacts& state, const Session value) { return value == Session::Current ? state.current : state.next; }
void boolean(UwfStateFacts& state, const BooleanProperty property, const Session scope, const bool value) {
  auto& fields = session(state, scope);
  switch (property) {
    case BooleanProperty::FilterEnabled:
      fields.filterEnabled = value;
      break;
    case BooleanProperty::HormEnabled:
      state.runtime.horm = value;
      break;
    case BooleanProperty::ShutdownPending:
      state.runtime.shutdownPending = value;
      break;
    case BooleanProperty::ServicingEnabled:
      fields.servicingEnabled = value;
      break;
    case BooleanProperty::PersistDomainSecretKey:
      fields.persistDomainSecretKey = value;
      break;
    case BooleanProperty::PersistTscal:
      fields.persistTscal = value;
      break;
    case BooleanProperty::OverlayCommit:
      state.runtime.fullCommit = value;
      break;
    case BooleanProperty::RegistryChangesAlwaysPersisted:
    case BooleanProperty::Count:
      break;
  }
}
void number(UwfStateFacts& state, const NumberProperty property, const Session scope, const std::uint32_t value) {
  auto& fields = session(state, scope);
  switch (property) {
    case NumberProperty::OverlayType:
      fields.overlayType = value;
      break;
    case NumberProperty::MaximumOverlaySize:
      fields.maximumOverlaySize = value;
      break;
    case NumberProperty::WarningThreshold:
      state.runtime.warningThreshold = value;
      break;
    case NumberProperty::CriticalThreshold:
      state.runtime.criticalThreshold = value;
      break;
    case NumberProperty::OverlayFlags:
      fields.overlayFlags.setKnown(value);
      break;
    case NumberProperty::ResetPersistentState:
      state.runtime.resetState.set(value);
      break;
    case NumberProperty::ResetPersistentStateSavedMode:
      fields.savedMode = value;
      break;
    case NumberProperty::Count:
      break;
  }
}
bool edit(std::optional<std::vector<std::string>>& list, const std::string& name, const ExclusionAction action) {
  if (action == ExclusionAction::Clear) {
    list = std::vector<std::string>{};
    return true;
  }
  if (!list) return false;
  auto& entries = *list;
  const auto found = std::ranges::find_if(entries, [&](const auto& entry) { return equalAsciiInsensitive(entry, name); });
  if (action == ExclusionAction::Add && found == entries.end()) entries.push_back(name);
  if (action == ExclusionAction::Remove && found != entries.end()) entries.erase(found);
  return true;
}
bool mayChangePersistentViews(const UwfStateFacts& state, const SetBoolean& operation) {
  if (operation.property == BooleanProperty::HormEnabled) return state.runtime.horm != operation.value;
  if (operation.property == BooleanProperty::ServicingEnabled) {
    // Entering servicing disables the filter. Leaving it restores a previously enabled filter.
    const auto& status = state.runtime.servicingStatus;
    const auto transitionFrom = operation.value ? servicingStatus::notStarted : servicingStatus::started;
    if (status && *status != transitionFrom && *status != servicingStatus::failed) return false;
    if (!operation.value && state.runtime.savedServicingFilter != SavedFilterState::Unknown && state.runtime.savedServicingFilter != SavedFilterState::Enabled)
      return false;
  } else if (operation.property != BooleanProperty::FilterEnabled)
    return false;
  // The filter setter creates automatic persistent views only on the loaded ROM transition from idle.
  return state.current.filterEnabled != false && state.current.overlayFlags.hasAny(flags::readOnlyMedia) != false &&
         state.runtime.romDisposition.equals(0) != false;
}
bool applyOfflineDiskPassthroughReset(UwfStateFacts& state) {
  if (state.runtime.controlDevicePresent == true) {
    // A runtime reset request can succeed without changing the observable reset
    // state, even in Persistent mode. Only reading the property back confirms
    // the resulting value; a successful write receipt alone does not.
    return false;
  } else if (state.runtime.controlDevicePresent == false) {
    const auto type = core::overlayTypeFromValue(state.next.overlayType);
    if (type == core::OverlayType::Disk) {
      state.next.overlayFlags.setBits(flags::passthrough, true);
      return true;
    }
    return type == core::OverlayType::RAM;
  }
  return false;
}
bool filter(UwfStateFacts& state, const bool enabled) {
  bool complete = state.current.filterEnabled.has_value();
  if (state.current.filterEnabled == true) {
    state.runtime.controlDevicePresent = true;
    const auto rom = state.current.overlayFlags.hasAny(flags::readOnlyMedia);
    if (rom == true) state.runtime.romDisposition.setBits(disposition::filterChange, true);
    if (!rom) complete = false;
  }
  const bool resetComplete = applyOfflineDiskPassthroughReset(state);
  state.next.filterEnabled = enabled;
  return complete && resetComplete;
}
bool horm(UwfStateFacts& state, const bool enabled) {
  const auto previous = state.runtime.horm;
  state.runtime.controlDevicePresent = true;
  if (previous && *previous != enabled) {
    if (enabled) {
      state.runtime.romDisposition = BitFacts::known(disposition::horm);
      state.runtime.fullCommit = false;
    } else {
      state.runtime.romDisposition.setBits(disposition::filterChange, true);
    }
  }
  state.runtime.horm = enabled;
  return previous.has_value();
}
bool overlayType(UwfStateFacts& state, const std::uint32_t type) {
  const auto previous = state.next.overlayType;
  if (previous) {
    const auto before = core::overlayTypeFromValue(*previous);
    const auto after = core::overlayTypeFromValue(type);
    const auto currentBits = state.next.overlayFlags.bits() ? state.next.overlayFlags.bits()->valueBits : 0u;
    state.next.overlayFlags.updateBits(core::overlayTypeFlagMask(before, after), core::overlayFlagsAfterTypeChange(before, after, currentBits));
  }
  state.next.overlayType = type;
  return previous.has_value();
}
void swapfile(UwfStateFacts& state, const std::string& volume) {
  const auto previousType = state.next.overlayType;
  const auto selectedId = normalizeVolumeId(volume);
  if (state.next.volumes) {
    state.next.volumes.forEachPresent([&](const std::string& id, VolumeStateFacts& observed) { observed.swapfileMarker = id == selectedId ? 1u : 0u; });
    if (auto* target = state.next.volumes.upsertIfObserved(selectedId)) target->swapfileMarker = 1u;
  }
  state.next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
  const auto before = core::overlayTypeFromValue(previousType);
  if (before != core::OverlayType::Unknown) {
    const auto currentBits = state.next.overlayFlags.bits() ? state.next.overlayFlags.bits()->valueBits : 0u;
    state.next.overlayFlags.updateBits(core::overlayStorageFlagMask(before), core::overlayFlagsAfterStorage(before, currentBits));
  } else {
    // Without the prior type, only Passthrough is a guaranteed flag receipt.
    // The required refresh determines the remaining storage effects.
    state.next.overlayFlags.setBits(flags::passthrough, true);
  }
}
}  // namespace

UwfStateUpdate recordUwfState(compat::UwfStateFacts& state, const compat::Request& request, const compat::Response& response,
                              const compat::UwfStateFacts* dispatchFacts) {
  using namespace compat;
  if (const auto* setter = std::get_if<SetBoolean>(&request);
      setter && response.effect != Effect::None && mayChangePersistentViews(dispatchFacts ? *dispatchFacts : state, *setter)) {
    // View creation/ejection can precede a later failure. Only a new observation can confirm readiness per volume.
    for (auto& [id, target] : state.targets) {
      (void)id;
      target.persistentFileViewReady.reset();
    }
  }
  if (!response.succeeded()) {
    // An authoritative NotFound from an exact GetVolume lookup confirms absence
    // in a partial inventory; single-property NotFound leaves volume presence unknown.
    if (isAuthoritativeVolumeAbsence(response)) {
      if (const auto* query = std::get_if<GetVolume>(&request)) session(state, query->session).volumes.markAbsent(query->volume);
    }
    return UwfStateUpdate::Complete;
  }
  bool complete = true;
  std::visit(
      [&](const auto& operation) {
        using R = std::decay_t<decltype(operation)>;
        if constexpr (std::is_same_v<R, GetBoolean>)
          boolean(state, operation.property, operation.session, std::get<bool>(response.value));
        else if constexpr (std::is_same_v<R, GetNumber>)
          number(state, operation.property, operation.session, std::get<std::uint32_t>(response.value));
        else if constexpr (std::is_same_v<R, SetBoolean>) {
          if (operation.property == BooleanProperty::FilterEnabled)
            complete = filter(state, operation.value);
          else if (operation.property == BooleanProperty::HormEnabled)
            complete = horm(state, operation.value);
          else if (operation.property == BooleanProperty::OverlayCommit) {
            if (state.current.overlayFlags.hasAny(flags::readOnlyMedia) == true) {
              state.runtime.fullCommit = true;
              state.runtime.romDisposition.setBits(disposition::fullCommit, true);
            }
            complete = false;
          } else {
            boolean(state, operation.property, Session::Next, operation.value);
            if (operation.property == BooleanProperty::ServicingEnabled) complete = false;
          }
          // Servicing's restoration and runtime receipt are read by the explicit
          // refresh after this successful entry point, not guessed from its flag.
        } else if constexpr (std::is_same_v<R, SetNumber>) {
          if (operation.property == NumberProperty::OverlayType)
            complete = overlayType(state, operation.value);
          else if (operation.property == NumberProperty::ResetPersistentState) {
            const bool saved = operation.value == static_cast<std::uint32_t>(ResetMode::Saved);
            complete = applyOfflineDiskPassthroughReset(state);
            if (saved) complete = false;
          } else
            number(state, operation.property, Session::Next, operation.value);
        } else if constexpr (std::is_same_v<R, SetOverlayOption>) {
          state.next.overlayFlags.setBits(core::overlayOptionMask(operation.option), operation.value);
        } else if constexpr (std::is_same_v<R, GetVolumes>) {
          session(state, operation.session).volumes.setInventory(std::get<VolumeInventory>(response.value));
        } else if constexpr (std::is_same_v<R, GetVolume>) {
          (void)session(state, operation.session).volumes.upsertVolumeIfObserved(operation.volume, std::get<Volume>(response.value));
        } else if constexpr (std::is_same_v<R, GetVolumeProperty>) {
          // Only update an already-present volume; never fabricate a half-populated entry.
          if (auto* volume = session(state, operation.session).volumes.findMutable(operation.volume))
            (operation.property == VolumeProperty::Protected ? volume->protectedVolume : volume->bindByDriveLetter) = std::get<bool>(response.value);
        } else if constexpr (std::is_same_v<R, AddVolume>) {
          if (auto* volume = state.next.volumes.upsertIfObserved(operation.volume)) {
            volume->protectedVolume = volume->bindByDriveLetter = false;
            volume->fileExclusions = std::vector<std::string>{};
            volume->swapfileMarker = 0u;
            volume->driveLetter = operation.driveLetter;
          }
          complete = false;
        } else if constexpr (std::is_same_v<R, RemoveVolume>) {
          if (state.next.volumes)
            state.next.volumes.markAbsent(operation.volume);
          else
            complete = false;
        } else if constexpr (std::is_same_v<R, SetVolume>) {
          const bool existed = state.next.volumes.find(operation.volume) != nullptr;
          if (auto* volume = state.next.volumes.upsertIfObserved(operation.volume)) {
            (operation.property == VolumeProperty::Protected ? volume->protectedVolume : volume->bindByDriveLetter) = operation.value;
            // Inserting a previously unenumerated volume records membership immediately,
            // but requires a refresh so its remaining volume metadata is observed.
            complete = existed;
          } else {
            complete = false;
          }
        } else if constexpr (std::is_same_v<R, GetFileExclusions>) {
          if (auto* volume = session(state, operation.session).volumes.findMutable(operation.volume))
            volume->fileExclusions = std::get<std::vector<std::string>>(response.value);
        } else if constexpr (std::is_same_v<R, GetRegistryExclusions>) {
          session(state, operation.session).registryExclusions = std::get<std::vector<std::string>>(response.value);
        } else if constexpr (std::is_same_v<R, EditFileExclusion>) {
          const bool existed = state.next.volumes.find(operation.volume) != nullptr;
          if (auto* volume = state.next.volumes.upsertIfObserved(operation.volume))
            complete = edit(volume->fileExclusions, operation.path, operation.action) && existed;
          else
            complete = false;
        } else if constexpr (std::is_same_v<R, EditRegistryExclusion>) {
          complete = edit(state.next.registryExclusions, operation.key, operation.action);
        } else if constexpr (std::is_same_v<R, GetSwapfileSize>) {
          if (auto* volume = session(state, operation.session).volumes.findMutable(operation.volume))
            volume->swapfileMarker = std::get<std::uint32_t>(response.value);
        } else if constexpr (std::is_same_v<R, CreateSwapfile>) {
          swapfile(state, operation.volume);
          complete = false;
        } else if constexpr (std::is_same_v<R, Power>) {
          if (state.current.filterEnabled == true) state.runtime.shutdownPending = true;
          complete = state.current.filterEnabled.has_value();
        }
        // ResetSettings has no fixed default payload. Its effects are published by
        // the explicit refresh without clearing the current snapshot beforehand.
        else if constexpr (std::is_same_v<R, ResetSettings>)
          complete = false;
      },
      request);
  return complete ? UwfStateUpdate::Complete : UwfStateUpdate::RefreshRequired;
}

std::optional<compat::Failure> postRefreshWriteFailure(const compat::UwfStateFacts& state, const compat::Request& request) {
  using namespace compat;
  if (const auto* number = std::get_if<SetNumber>(&request)) {
    if (number->property == NumberProperty::ResetPersistentState)
      if (const auto* failure = state.runtime.resetState.failure()) return *failure;
    if (number->property == NumberProperty::OverlayFlags)
      if (const auto* failure = state.next.overlayFlags.failure()) return *failure;
  } else if (std::holds_alternative<SetOverlayOption>(request)) {
    if (const auto* failure = state.next.overlayFlags.failure()) return *failure;
  }
  return {};
}
}  // namespace uwf::app
