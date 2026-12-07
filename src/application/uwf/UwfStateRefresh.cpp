// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/uwf/UwfStateRefresh.h"

#include <algorithm>
#include <set>

#include "application/uwf/UwfStateUpdates.h"

namespace uwf::app {
namespace {
using namespace compat;
template <class T>
T observationValue(const Response& observed) {
  const auto effect = combineEffects(observed.effect, observed.failure ? observed.failure->effect : Effect::None);
  if (effect != Effect::None)
    throw Error(readOnlyEffectViolation(observed.failure.value_or(Failure{}), effect, "A host observation reported a mutation effect"));
  if (observed.failure) throw Error(*observed.failure);
  if (const auto* value = std::get_if<T>(&observed.value)) return *value;
  throw Error({ErrorKind::Protocol, Effect::None, "The host observation returned an invalid value", {}});
}
enum class ObservationScope { Core, Capability };

enum class RefreshDegradePolicy { Fatal, AlwaysOptional, AbsentOnly, FieldIssue };

// Classify how each refresh read degrades when non-fatal (Effect::None, non-canceled):
// - AlwaysOptional: PersistDomainSecretKey, PersistTscal, ServicingEnabled, SavedMode, SwapfileSize.
// - AbsentOnly: OverlayCommit (WMI-only hosts lack it; runtime failure when active is global).
// - FieldIssue: OverlayFlags & ResetPersistentState (host-absent -> Unsupported;
//   runtime failure records a per-field issue without blocking unrelated writes).
RefreshDegradePolicy refreshDegradePolicy(const Request& request) noexcept {
  if (const auto* boolean = std::get_if<GetBoolean>(&request)) {
    if (boolean->property == BooleanProperty::PersistDomainSecretKey || boolean->property == BooleanProperty::PersistTscal ||
        boolean->property == BooleanProperty::ServicingEnabled)
      return RefreshDegradePolicy::AlwaysOptional;
    if (boolean->property == BooleanProperty::OverlayCommit) return RefreshDegradePolicy::AbsentOnly;
    return RefreshDegradePolicy::Fatal;
  }
  if (const auto* number = std::get_if<GetNumber>(&request)) {
    if (number->property == NumberProperty::ResetPersistentStateSavedMode) return RefreshDegradePolicy::AlwaysOptional;
    if (number->property == NumberProperty::OverlayFlags || number->property == NumberProperty::ResetPersistentState) return RefreshDegradePolicy::FieldIssue;
    return RefreshDegradePolicy::Fatal;
  }
  return std::holds_alternative<GetSwapfileSize>(request) ? RefreshDegradePolicy::AlwaysOptional : RefreshDegradePolicy::Fatal;
}

// True when every backend rejected the capability as absent/unavailable without
// dispatching a runtime failure (probe-time Unsupported/Unavailable, or a
// dispatch-time Unsupported with Effect::None such as CSP REGDB_E_CLASSNOTREG).
bool isUnavailableWithoutRuntimeFailure(const Response& response) noexcept {
  return response.failure && response.failure->effect == Effect::None && response.failure->kind == ErrorKind::Unavailable && !response.attempts.empty() &&
         std::ranges::all_of(response.attempts, [](const Attempt& attempt) {
           if (attempt.failure) return attempt.failure->kind == ErrorKind::Unsupported && attempt.failure->effect == Effect::None;
           return attempt.capability.support == Support::Unsupported || attempt.capability.support == Support::Unavailable;
         });
}

void observeEnvironment(const UwfStateEnvironment& environment, const std::optional<bool> currentFilter, UwfStateFacts& state, const Context& context,
                        Response& result) {
  const bool commitRuntimeOnly = context.refreshScope == RefreshScope::CommitRuntime;
  const auto report = [&](const char* name, ObservationScope scope, Failure failure) {
    if (scope == ObservationScope::Capability && failure.kind != ErrorKind::Canceled && failure.effect == Effect::None) {
      result.warnings.push_back(std::string(name) + ": " + failure.message);
      return;
    }
    if (failure.diagnostics.empty()) failure.diagnostics.push_back({"StateRefresh", name, 0, failure.message});
    result.effect = combineEffects(result.effect, failure.effect);
    if (result.failure) {
      result.failure->effect = combineEffects(result.failure->effect, failure.effect);
      result.failure->diagnostics.insert(result.failure->diagnostics.end(), failure.diagnostics.begin(), failure.diagnostics.end());
    } else {
      result.failure = std::move(failure);
    }
  };
  const auto observe = [&](const char* name, ObservationScope scope, const auto& read) {
    if (context.stop.stop_requested()) return;
    try {
      read();
    } catch (const Error& error) {
      report(name, scope, error.failure());
    } catch (const std::exception& error) {
      report(name, scope, {ErrorKind::Failed, Effect::None, error.what(), {}});
    }
  };
  const auto boolean = [&](const auto& read, std::optional<bool>& field, const char* name) {
    if (!read) return;
    field.reset();
    observe(name, ObservationScope::Capability, [&] { field = observationValue<bool>(read(context)); });
  };
  if (environment.isAdministrator) {
    state.administrator.reset();
    observe("Administrator", ObservationScope::Core, [&] { state.administrator = environment.isAdministrator(); });
  }
  if (environment.systemVolumeId) {
    state.systemVolumeId.reset();
    observe("System volume", ObservationScope::Core, [&] {
      const auto observed = environment.systemVolumeId();
      if (!observed) return;
      const auto id = parseVolumeId(*observed);
      if (!id) throw Error({ErrorKind::Protocol, Effect::None, "The system volume observation returned an invalid identity", {}});
      state.systemVolumeId = *id;
    });
  }
  if (currentFilter != false && environment.romDisposition) {
    state.runtime.controlDevicePresent.reset();
    state.runtime.romDisposition = {};
    observe("ROM disposition", ObservationScope::Capability, [&] {
      try {
        state.runtime.romDisposition = BitFacts::known(observationValue<std::uint32_t>(environment.romDisposition(context)));
        state.runtime.controlDevicePresent = true;
      } catch (const Error& error) {
        if (error.failure().kind == ErrorKind::NotFound && error.failure().effect == Effect::None) state.runtime.controlDevicePresent = false;
        throw;
      }
    });
  }
  if (commitRuntimeOnly) return;

  if (environment.hiberFileExists) {
    state.runtime.hiberFile.reset();
    observe("Hibernation file", ObservationScope::Capability, [&] { state.runtime.hiberFile = environment.hiberFileExists(); });
  }
  state.runtime.hormUnprotectedVolumes.reset();
  if (environment.volumeProtectionInventory) {
    state.runtime.protectScope = Failure{ErrorKind::Unavailable, Effect::None, "The physical volume protection inventory did not complete", {}};
    for (auto& [id, target] : state.targets) {
      (void)id;
      target.volumeEligibility.reset();
    }
    // Windows registration eligibility depends on the filter state for this boot.
    if (currentFilter) {
      observe("Physical volume protection inventory", ObservationScope::Capability, [&] {
        try {
          auto inventory = environment.volumeProtectionInventory(*currentFilter, context);
          result.warnings.insert(result.warnings.end(), inventory.warnings.begin(), inventory.warnings.end());
          for (const auto& [id, admission] : inventory.admissions) state.targets[normalizeVolumeId(id)].volumeEligibility = admission;
          if (currentFilter == true && inventory.hormUnprotectedVolumes) {
            state.runtime.hormVolumesProtected = inventory.hormUnprotectedVolumes->empty();
            state.runtime.hormUnprotectedVolumes = std::move(*inventory.hormUnprotectedVolumes);
          }
          if (auto* failure = std::get_if<Failure>(&inventory.scope)) {
            state.runtime.protectScope = *failure;
            throw Error(std::move(*failure));
          }
          state.runtime.protectScope = std::get<std::vector<std::string>>(std::move(inventory.scope));
        } catch (const Error& error) {
          state.runtime.protectScope = error.failure();
          throw;
        } catch (const std::exception& error) {
          state.runtime.protectScope = Failure{ErrorKind::Failed, Effect::None, error.what(), {}};
          throw;
        }
      });
    }
  }
  if (currentFilter != false && !state.runtime.hormUnprotectedVolumes)
    boolean(environment.hormVolumeProtection, state.runtime.hormVolumesProtected, "HORM volume protection");
  boolean(environment.capturedSettingsAvailable, state.capturedSettingsAvailable, "Captured settings");
  boolean(environment.shutdownPrivilegeAvailable, state.runtime.shutdownPrivilegeAvailable, "Shutdown privilege");
  if (environment.servicingAdmission) {
    state.runtime.servicingStatus.reset();
    state.runtime.savedServicingFilter = SavedFilterState::Unknown;
    observe("Servicing state", ObservationScope::Capability, [&] {
      const auto observed = environment.servicingAdmission(context);
      if (const auto* failure = std::get_if<Failure>(&observed)) throw Error(*failure);
      const auto& value = std::get<ServicingAdmissionFacts>(observed);
      state.runtime.servicingStatus = value.status;
      state.runtime.savedServicingFilter = savedFilterStateFrom(value.savedFilter);
    });
  }
  if (environment.currentControlSet) {
    state.runtime.currentControlSet.reset();
    observe("Current control set", ObservationScope::Capability, [&] { state.runtime.currentControlSet = environment.currentControlSet(); });
  }
}
}  // namespace

compat::Response readUwfState(const compat::UwfTransport& transport, compat::UwfStateFacts& state, const compat::Context& context,
                              const std::function<void(const ReadUwfEnvironment&)>& withEnvironment) {
  using namespace compat;
  const bool commitRuntimeOnly = context.refreshScope == RefreshScope::CommitRuntime;
  if (commitRuntimeOnly) {
    state.current = {};
    state.next = {};
    state.runtime = {};
    state.capturedSettingsAvailable.reset();
    for (auto& [id, target] : state.targets) {
      (void)id;
      target.volumeEligibility.reset();
    }
  }
  Response result = Response::success();
  std::optional<bool> currentFilter;
  std::set<std::string> priorVolumes;
  for (const auto* observed : {&state.current, &state.next})
    if (const auto* present = observed->volumes.present())
      for (const auto& [id, _] : *present) priorVolumes.insert(id);
  // Clear transient per-target request facts on the candidate copy so a refresh
  // never retains stale file-target or root-availability observations from a prior operation.
  state.componentAvailable.reset();
  state.fileObservation.reset();
  state.current.overlayFlags.reset();
  state.next.overlayFlags.reset();
  state.runtime.resetState.reset();
  state.runtime.protectScope = std::monostate{};
  const auto clearOptionalField = [&](const Request& request, const bool unsupported, const std::optional<Failure>& fieldFailure) {
    if (const auto* boolean = std::get_if<GetBoolean>(&request)) {
      auto& session = boolean->session == Session::Current ? state.current : state.next;
      if (boolean->property == BooleanProperty::PersistDomainSecretKey)
        session.persistDomainSecretKey.reset();
      else if (boolean->property == BooleanProperty::PersistTscal)
        session.persistTscal.reset();
      else if (boolean->property == BooleanProperty::ServicingEnabled)
        session.servicingEnabled.reset();
      else if (boolean->property == BooleanProperty::OverlayCommit)
        state.runtime.fullCommit.reset();
    } else if (const auto* number = std::get_if<GetNumber>(&request)) {
      auto& session = number->session == Session::Current ? state.current : state.next;
      if (number->property == NumberProperty::ResetPersistentStateSavedMode)
        session.savedMode.reset();
      else if (number->property == NumberProperty::OverlayFlags) {
        session.overlayFlags = unsupported    ? ObservedBitFacts::unsupported()
                               : fieldFailure ? ObservedBitFacts::failed(*fieldFailure)
                                              : ObservedBitFacts::unknown();
      } else if (number->property == NumberProperty::ResetPersistentState) {
        state.runtime.resetState = unsupported    ? core::Observed<std::uint32_t, Failure>::unsupported()
                                   : fieldFailure ? core::Observed<std::uint32_t, Failure>::failed(*fieldFailure)
                                                  : core::Observed<std::uint32_t, Failure>::unknown();
      }
    } else if (const auto* swap = std::get_if<GetSwapfileSize>(&request)) {
      auto& session = swap->session == Session::Current ? state.current : state.next;
      if (auto* found = session.volumes.findMutable(swap->volume)) found->swapfileMarker.reset();
    }
  };
  const UwfTransport::ReadBatch batch(transport);
  const auto read = [&](const Request& request) {
    Response response;
    try {
      response = batch.read(request, context);
    } catch (const Error& error) {
      response = Response::fail(error.failure());
      response.attempts = error.attempts();
    } catch (const std::exception& error) {
      response = Response::fail(ErrorKind::Failed, error.what());
    } catch (...) {
      response = Response::fail(ErrorKind::Failed, "The UWF refresh raised an unknown exception");
    }
    (void)recordUwfState(state, request, response);
    result.attempts.insert(result.attempts.end(), response.attempts.begin(), response.attempts.end());
    result.warnings.insert(result.warnings.end(), response.warnings.begin(), response.warnings.end());
    result.effect = combineEffects(result.effect, response.effect);
    if (response.failure) {
      const bool nonFatalRead = response.failure->effect == Effect::None && response.failure->kind != ErrorKind::Canceled;
      const auto policy = refreshDegradePolicy(request);
      const bool optionalDegrade = policy == RefreshDegradePolicy::AlwaysOptional && nonFatalRead;
      const bool absentPolicyDegrade =
          (policy == RefreshDegradePolicy::AbsentOnly && (isCapabilityAbsentOnHost(response) || isUnavailableWithoutRuntimeFailure(response))) ||
          (policy == RefreshDegradePolicy::FieldIssue && isCapabilityAbsentOnHost(response));
      const bool fieldFailureDegrade = !absentPolicyDegrade && policy == RefreshDegradePolicy::FieldIssue && nonFatalRead;
      if (optionalDegrade || absentPolicyDegrade || fieldFailureDegrade) {
        clearOptionalField(request, absentPolicyDegrade, fieldFailureDegrade ? response.failure : std::optional<Failure>{});
        result.warnings.push_back(operationName(request) + ": " + response.failure->message);
      } else {
        if (!result.failure)
          result.failure = response.failure;
        else {
          result.failure->diagnostics.insert(result.failure->diagnostics.end(), response.failure->diagnostics.begin(), response.failure->diagnostics.end());
          result.failure->diagnostics.push_back({"UwfStateRefresh", operationName(request), 0, response.failure->message});
        }
        result.failure->effect = combineEffects(result.failure->effect, response.failure->effect);
      }
    }
    return response;
  };
  const auto readRootFilterEnabled = [&](const Session scope) -> bool {
    if (context.stop.stop_requested()) return true;
    const auto response = read(GetBoolean{BooleanProperty::FilterEnabled, scope});
    if (scope != Session::Current) return true;
    if (response.succeeded()) {
      currentFilter = std::get<bool>(response.value);
      state.componentAvailable = true;
      return true;
    }
    if (isUwfComponentAbsentOnHost(response)) {
      state.componentAvailable = false;
      if (result.failure) result.failure->kind = ErrorKind::Unsupported;
      return false;
    }
    return true;
  };
  for (const auto scope : {Session::Current, Session::Next}) {
    if (!readRootFilterEnabled(scope)) return result;
    if (commitRuntimeOnly) {
      for (const auto property : {NumberProperty::OverlayType, NumberProperty::OverlayFlags}) {
        if (context.stop.stop_requested()) break;
        (void)read(GetNumber{property, scope});
      }
      if (context.stop.stop_requested()) break;
      const auto inventory = read(GetVolumes{scope});
      if (scope == Session::Current && inventory.succeeded()) {
        for (const auto& volume : std::get<VolumeInventory>(inventory.value).volumes) {
          if (context.stop.stop_requested()) break;
          (void)read(GetFileExclusions{volume.id, scope});
        }
      }
      continue;
    }
    for (const auto property : {BooleanProperty::ServicingEnabled, BooleanProperty::PersistDomainSecretKey, BooleanProperty::PersistTscal}) {
      if (context.stop.stop_requested()) break;
      (void)read(GetBoolean{property, scope});
    }
    for (const auto property :
         {NumberProperty::OverlayType, NumberProperty::MaximumOverlaySize, NumberProperty::OverlayFlags, NumberProperty::ResetPersistentStateSavedMode}) {
      if (context.stop.stop_requested()) break;
      (void)read(GetNumber{property, scope});
    }
    if (context.stop.stop_requested()) break;
    const auto inventory = read(GetVolumes{scope});
    if (inventory.succeeded()) {
      for (const auto& volume : std::get<VolumeInventory>(inventory.value).volumes) {
        if (context.stop.stop_requested()) break;
        (void)read(GetFileExclusions{volume.id, scope});
        if (context.stop.stop_requested()) break;
        (void)read(GetSwapfileSize{volume.id, scope});
      }
    }
    if (context.stop.stop_requested()) break;
    (void)read(GetRegistryExclusions{scope});
  }
  const std::vector<BooleanProperty> runtimeBooleans =
      commitRuntimeOnly ? std::vector{BooleanProperty::HormEnabled, BooleanProperty::OverlayCommit}
                        : std::vector{BooleanProperty::HormEnabled, BooleanProperty::OverlayCommit, BooleanProperty::ShutdownPending};
  for (const auto property : runtimeBooleans) {
    if (context.stop.stop_requested()) break;
    if (property == BooleanProperty::OverlayCommit && currentFilter != true) {
      // Only this refresh's FilterEnabled receipt can establish an inactive session.
      if (currentFilter == false) (void)recordUwfState(state, GetBoolean{property}, Response::success(false));
      continue;
    }
    (void)read(GetBoolean{property});
  }
  const std::vector<NumberProperty> runtimeNumbers =
      commitRuntimeOnly ? std::vector{NumberProperty::ResetPersistentState}
                        : std::vector{NumberProperty::ResetPersistentState, NumberProperty::WarningThreshold, NumberProperty::CriticalThreshold};
  for (const auto property : runtimeNumbers) {
    if (context.stop.stop_requested()) break;
    (void)read(GetNumber{property});
  }
  if (!context.stop.stop_requested()) {
    // Only this refresh's Current filter read confirms that the UWF control device is absent.
    if (currentFilter == false) {
      state.runtime.controlDevicePresent = false;
      state.runtime.romDisposition = {};
      state.runtime.hormVolumesProtected.reset();
      state.runtime.hormUnprotectedVolumes.reset();
    }
    if (withEnvironment)
      withEnvironment([&](const UwfStateEnvironment& environment) { observeEnvironment(environment, currentFilter, state, context, result); });
    // When GetVolumes returned a best-effort partial inventory (e.g. WMI), confirm
    // known system and physical volumes missing from the list via exact GetVolume
    // queries so omitted protected volumes are recovered with full metadata (including
    // DriveLetter) and genuinely absent ones are confirmed in the absent set.
    std::set<std::string> candidateVolumes = std::move(priorVolumes);
    if (state.systemVolumeId) candidateVolumes.insert(*state.systemVolumeId);
    for (const auto& [id, _] : state.targets) candidateVolumes.insert(id);
    for (const auto* observed : {&state.current, &state.next})
      if (const auto* present = observed->volumes.present())
        for (const auto& [id, _] : *present) candidateVolumes.insert(id);
    if (const auto* protectScope = knownProtectScope(state.runtime)) {
      for (const auto& id : *protectScope)
        if (const auto parsed = parseVolumeId(id)) candidateVolumes.insert(*parsed);
    }
    bool canceled = false;
    for (const auto scope : {Session::Current, Session::Next}) {
      if (canceled || context.stop.stop_requested()) break;
      auto& session = scope == Session::Current ? state.current : state.next;
      if (!session.volumes || session.volumes.complete()) continue;
      for (const auto& id : candidateVolumes) {
        if (canceled || context.stop.stop_requested()) break;
        if (session.volumes.presence(id).has_value()) continue;
        const auto query = GetVolume{id, scope};
        Response vol;
        try {
          vol = batch.read(query, context);
        } catch (const Error& error) {
          vol = Response::fail(error.failure());
          vol.attempts = error.attempts();
        } catch (const std::exception& error) {
          vol = Response::fail(ErrorKind::Failed, error.what());
        } catch (...) {
          vol = Response::fail(ErrorKind::Failed, "The UWF volume lookup raised an unknown exception");
        }
        result.attempts.insert(result.attempts.end(), vol.attempts.begin(), vol.attempts.end());
        result.warnings.insert(result.warnings.end(), vol.warnings.begin(), vol.warnings.end());
        result.effect = combineEffects(result.effect, vol.effect);
        (void)recordUwfState(state, query, vol);
        if (vol.succeeded()) {
          if (scope == Session::Current || !commitRuntimeOnly) {
            if (context.stop.stop_requested()) break;
            (void)read(GetFileExclusions{id, scope});
          }
          if (!commitRuntimeOnly) {
            if (context.stop.stop_requested()) break;
            (void)read(GetSwapfileSize{id, scope});
          }
        } else if (vol.failure && !isAuthoritativeVolumeAbsence(vol)) {
          if (vol.failure->effect != Effect::None || vol.failure->kind == ErrorKind::Canceled) {
            if (!result.failure) {
              result.failure = vol.failure;
            } else {
              result.failure->diagnostics.insert(result.failure->diagnostics.end(), vol.failure->diagnostics.begin(), vol.failure->diagnostics.end());
              result.failure->diagnostics.push_back({"UwfStateRefresh", operationName(query), 0, vol.failure->message});
            }
            result.failure->effect = combineEffects(result.failure->effect, vol.failure->effect);
            if (vol.failure->kind == ErrorKind::Canceled) {
              canceled = true;
              break;
            }
          } else {
            result.warnings.push_back(operationName(query) + ": " + vol.failure->message);
          }
        }
      }
    }
  }
  if (context.stop.stop_requested() && !result.failure) result.failure = Failure{ErrorKind::Canceled, Effect::None, "The UWF refresh was canceled", {}};
  return result;
}
}  // namespace uwf::app
