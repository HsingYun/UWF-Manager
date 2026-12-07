// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/uwf/UwfOperations.h"

#include <algorithm>
#include <exception>
#include <limits>
#include <type_traits>
#include <utility>
#include <vector>

#include "application/uwf/UwfStateUpdates.h"
#include "domain/uwf/model/OverlayType.h"
#include "domain/uwf/policies/CommitPolicy.h"
#include "domain/uwf/policies/CompatPolicies.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/OverlayPolicy.h"
#include "domain/uwf/policies/RequestAdmissionRules.h"
#include "domain/uwf/policies/UwfConstraints.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/paths/DriveLetter.h"
#include "foundation/paths/RegistryPath.h"
#include "foundation/text/StringUtil.h"

namespace uwf::app {
namespace {
using namespace compat;
bool fullCommitAlreadyRequested(const UwfStateFacts& facts) { return facts.current.filterEnabled != false && individualCommitState(facts).fullCommitActive(); }
const SessionStateFacts& sessionFacts(const UwfStateFacts& facts, const Session session) { return session == Session::Current ? facts.current : facts.next; }
const std::optional<std::vector<std::string>>& exclusionFacts(const UwfStateFacts& facts, const GetFileExclusions& request) {
  if (const auto* target = findVolumeFacts(sessionFacts(facts, request.session), request.volume)) return target->fileExclusions;
  static const std::optional<std::vector<std::string>> unknown;
  return unknown;
}
Capability combineCapability(Capability first, const Capability& next) {
  if (first.support == Support::Unsupported || first.support == Support::Unavailable) return first;
  if (next.support == Support::Unsupported || next.support == Support::Unavailable) return next;
  return first.support == Support::Unknown ? first : next.support == Support::Unknown ? next : first;
}

SetVolume volumePropertyWrite(const SetVolume& request) { return {request.volume, request.property, request.value}; }

template <class RequestType>
std::vector<Request> volumeRegistrationSteps(const RequestType& request, const AddVolume& registration) {
  std::vector<Request> steps{registration};
  // AddVolume creates an unprotected, identity-bound registration. Only emit
  // Protected=true for SetVolume and BindByDriveLetter=true when explicitly requested.
  if constexpr (std::is_same_v<RequestType, SetVolume>) steps.emplace_back(SetVolume{request.volume, VolumeProperty::Protected, true});
  if (request.bindByDriveLetterOnCreate == true) steps.emplace_back(SetVolume{request.volume, VolumeProperty::BindByDriveLetter, true});
  return steps;
}

class Operation {
 public:
  Operation(const UwfTransport& downstream, const Context& context)
      : downstream(downstream), context(context), facts(context.facts ? *context.facts : unknownFacts) {}
  [[noreturn]] void fail(const ErrorKind kind, std::string message) const { throw Error({kind, effect, std::move(message), {}, readCompletion}, attempts); }
  template <class T>
  const T& require(const std::optional<T>& fact, const char* description) const {
    if (!fact) fail(ErrorKind::Unavailable, std::string("The shared UWF state has no ") + description);
    return *fact;
  }
  std::optional<VolumeAdmission> volumeAdmission(const std::string& volume) const {
    const auto found = facts.targets.find(normalizeVolumeId(volume));
    return found == facts.targets.end() ? std::nullopt : found->second.volumeEligibility;
  }
  void requireRegistrationEligibility(const std::string& volume) const {
    const auto admission = volumeAdmission(volume);
    if (!admission) fail(ErrorKind::Unavailable, "The shared UWF state has no physical volume admission");
    if (!admission->fixedMedia) fail(ErrorKind::Protocol, "The shared physical volume admission is inconsistent");
  }
  void fileIdentity(const std::string& volume, const bool deletion) const {
    const auto* current = findVolumeFacts(facts.current, volume);
    if (!current) fail(ErrorKind::Unavailable, "The shared UWF state has no Current file maintenance mapping");
    // When Current DriveLetter is non-empty, file maintenance addresses the target
    // using DriveLetter + FileName without falling back to the volume GUID. Only
    // CommitFileDeletion on a GUID-only volume (empty configured drive letter) may
    // proceed without a matching physical drive letter.
    const auto& configured = require(current->driveLetter, "Current configured drive letter");
    const auto physical = resolvedPhysicalDriveLetter(facts, volume, current->driveLetter);
    if (configured.empty()) {
      if (!deletion) fail(ErrorKind::Unsupported, "Individual file maintenance requires an existing drive-letter mapping");
      if (physical && !physical->empty() && !drive::isDriveLetter(*physical))
        fail(ErrorKind::Protocol, "The shared file maintenance mapping is not an exact drive prefix");
      return;
    }
    if (!drive::isDriveLetter(configured)) fail(ErrorKind::Protocol, "The shared file maintenance mapping is not an exact drive prefix");
    if (!physical) fail(ErrorKind::Unavailable, "The shared UWF state has no physical drive letter");
    if (physical->empty()) fail(ErrorKind::Unsupported, "Individual file maintenance requires an existing drive-letter mapping");
    if (!drive::isDriveLetter(*physical)) fail(ErrorKind::Protocol, "The shared file maintenance mapping is not an exact drive prefix");
    if (!equalAsciiInsensitive(configured, *physical))
      fail(ErrorKind::Conflict, "The configured Current drive letter does not identify the selected physical volume");
  }
  void validateFileObservation(const Request& request, const std::string& volume) const {
    const auto* file = matchingFileObservation(facts, request, normalizeVolumeId(volume));
    if (!file) return;
    if (file->kind < FileMaintenanceKind::Missing || file->kind > FileMaintenanceKind::NonemptyDirectory)
      fail(ErrorKind::Protocol, "The shared file target kind is not recognized");
  }
  void checkDispatch(const Request& request) const {
    if (context.stop.stop_requested()) fail(ErrorKind::Canceled, "UWF operation canceled before dispatch");
    if (const auto write = configurationWrite(request)) {
      const auto mode = configurationModeState(facts);
      const auto restriction = core::configurationWriteRestriction(mode, *write);
      if (core::configurationWriteBlocked(mode, restriction, *write))
        fail(restriction == core::ConfigurationWriteRestriction::Unknown ? ErrorKind::Unavailable : ErrorKind::AccessDenied,
             core::configurationWriteReason(restriction));
    }
  }
  Response send(const Request& request) {
    checkDispatch(request);
    Response response;
    try {
      const bool enumeration = std::holds_alternative<GetOverlayFiles>(request);
      if (enumeration) readCompletion = ReadCompletion::Unknown;
      response = downstream.execute(request, context);
      if (enumeration) readCompletion = response.failure ? response.failure->readCompletion : ReadCompletion::ProviderCompleted;
    } catch (const Error& error) {
      if (std::holds_alternative<GetOverlayFiles>(request)) readCompletion = error.failure().readCompletion;
      auto failure = error.failure();
      failure.effect = combineEffects(effect, failure.effect);
      auto history = attempts;
      history.insert(history.end(), error.attempts().begin(), error.attempts().end());
      throw Error(std::move(failure), std::move(history));
    } catch (const std::exception& error) {
      if (isWrite(request)) effect = combineEffects(effect, Effect::Uncertain);
      if (std::holds_alternative<GetOverlayFiles>(request)) throw Error({ErrorKind::Failed, effect, error.what(), {}, readCompletion}, attempts);
      fail(ErrorKind::Failed, error.what());
    } catch (...) {
      if (isWrite(request)) effect = combineEffects(effect, Effect::Uncertain);
      if (std::holds_alternative<GetOverlayFiles>(request))
        throw Error({ErrorKind::Failed, effect, "UWF primitive raised an unknown exception", {}, readCompletion}, attempts);
      fail(ErrorKind::Failed, "UWF primitive raised an unknown exception");
    }
    effect = combineEffects(effect, response.effect);
    attempts.insert(attempts.end(), response.attempts.begin(), response.attempts.end());
    warnings.insert(warnings.end(), response.warnings.begin(), response.warnings.end());
    if (response.failure) {
      auto failure = std::move(*response.failure);
      failure.effect = combineEffects(effect, failure.effect);
      throw Error(std::move(failure), attempts);
    }
    return response;
  }
  Response success() const {
    auto response = Response::success(std::monostate{}, effect);
    response.attempts = attempts;
    response.warnings = warnings;
    return response;
  }
  template <class RequestType>
  void create(const RequestType& request, const AddVolume& registration) {
    if (const auto rejected = requestAdmissionFailure(registration, facts)) throw Error(rejected->failure());
    requireRegistrationEligibility(request.volume);
    const auto support = probeUwfOperation(downstream, request, context);
    if (support.support == Support::Unsupported || support.support == Support::Unavailable)
      fail(support.support == Support::Unsupported ? ErrorKind::Unsupported : ErrorKind::Unavailable, support.reason);
    for (const auto& step : volumeRegistrationSteps(request, registration)) (void)send(step);
  }
  // Missing observations belong to this operation, avoiding a dynamically
  // initialized process-wide sentinel and its shutdown-order dependencies.
  const UwfStateFacts unknownFacts{};
  const UwfTransport& downstream;
  const Context& context;
  const UwfStateFacts& facts;
  Effect effect = Effect::None;
  ReadCompletion readCompletion = ReadCompletion::NotDispatched;
  std::vector<Attempt> attempts;
  std::vector<std::string> warnings;
};

void run(Operation& command, const SetBoolean& request) {
  const auto& facts = command.facts;
  switch (request.property) {
    case BooleanProperty::FilterEnabled:
      if (facts.next.filterEnabled == request.value) return;
      break;
    case BooleanProperty::HormEnabled:
      // RequestAdmissionRules rejects proven controlDevicePresent == false even
      // for same-value requests; short-circuiting a matching state avoids dispatch
      // when control-device presence is unobserved (e.g. WMI-only).
      if (facts.runtime.horm == request.value) return;
      // When the UWF control device is absent, enabling/disabling HORM can trigger
      // an unintended rollback writing the inverted HORM flag and BCD entries;
      // require a confirmed control device before dispatch.
      if (facts.runtime.controlDevicePresent != true) command.fail(ErrorKind::Unavailable, "The required UWF control device is unavailable");
      break;
    case BooleanProperty::ServicingEnabled: {
      if (!facts.runtime.servicingStatus) throw Error(missingServicingStatus().failure());
      const auto status = *facts.runtime.servicingStatus;
      if (isServicingExit(request.value, status) && facts.runtime.savedServicingFilter == SavedFilterState::Unknown)
        command.fail(ErrorKind::Unavailable, "The shared UWF state has no saved servicing filter state");
      break;
    }
    case BooleanProperty::OverlayCommit:
      if (fullCommitAlreadyRequested(facts)) return;
      if (facts.current.overlayFlags.hasAny(flags::readOnlyMedia) == true && facts.runtime.romDisposition.equals(0) != true)
        command.fail(ErrorKind::Unavailable, "The shared UWF state does not establish an idle ROM disposition");
      break;
    default:
      break;
  }
  (void)command.send(request);
}
void run(Operation& command, const SetNumber& request) {
  const auto& facts = command.facts;
  if (request.property == NumberProperty::MaximumOverlaySize) {
    if (facts.runtime.criticalThreshold && request.value < *facts.runtime.criticalThreshold)
      command.warnings.emplace_back("The maximum overlay size is below the critical threshold");
    if (facts.runtime.warningThreshold && request.value < *facts.runtime.warningThreshold)
      command.warnings.emplace_back("The maximum overlay size is below the warning threshold");
  } else if (request.property == NumberProperty::WarningThreshold || request.property == NumberProperty::CriticalThreshold) {
    const bool warning = request.property == NumberProperty::WarningThreshold;
    const auto& other = warning ? facts.runtime.criticalThreshold : facts.runtime.warningThreshold;
    if (facts.next.maximumOverlaySize && request.value > *facts.next.maximumOverlaySize)
      command.warnings.emplace_back("The overlay threshold exceeds the next-session maximum overlay size");
    if (other && (warning ? request.value > *other : request.value < *other))
      command.warnings.emplace_back("The warning threshold exceeds the critical threshold");
  } else if (request.property == NumberProperty::ResetPersistentState) {
    (void)command.require(facts.runtime.controlDevicePresent, "control-device availability");
    // Saved is an argument of the native reset capability. Its entry point
    // resolves that selector; do not compose a separate policy getter here.
  }
  (void)command.send(request);
}
void run(Operation& command, const SetOverlayOption& request) {
  const auto& observed = command.facts.next.overlayFlags;
  const auto complete = observed.completeValue();
  if (!complete) {
    if (observed.isUnsupported()) command.fail(ErrorKind::Unsupported, "No UWF backend provides Next overlay flags");
    if (const auto* issueFailure = observed.failure()) {
      auto reported = *issueFailure;
      reported.effect = command.effect;
      throw Error(std::move(reported), command.attempts);
    }
    command.fail(ErrorKind::Unavailable, "The shared UWF state has no complete Next overlay flags");
  }
  const auto mask = core::overlayOptionMask(request.option);
  (void)command.send(SetNumber{NumberProperty::OverlayFlags, request.value ? (*complete | mask) : (*complete & ~mask)});
}
void run(Operation& command, const SetVolume& request) {
  const auto present = volumePresence(command.facts.next, request.volume);
  if (!present) command.fail(ErrorKind::Unavailable, "The shared UWF state has no Next volume membership");
  if (const auto registration = requiredVolumeRegistration(request, present)) {
    command.create(request, *registration);
    return;
  }
  if (!*present) command.fail(ErrorKind::NotFound, "The UWF volume is not configured for the next session");
  const auto* volume = findVolumeFacts(command.facts.next, request.volume);
  if (request.property == VolumeProperty::Protected && volume && volume->protectedVolume == request.value) return;
  (void)command.send(volumePropertyWrite(request));
}
void run(Operation& command, const CreateSwapfile& request) {
  const auto present = volumePresence(command.facts.next, request.volume);
  if (!present) command.fail(ErrorKind::Unavailable, "The shared UWF state has no Next volume membership");
  if (const auto registration = requiredVolumeRegistration(request, present)) command.create(request, *registration);
  (void)command.send(request);
}
template <class R>
void editExclusion(Operation& command, const R& request) {
  constexpr bool file = std::is_same_v<R, EditFileExclusion>;
  const std::optional<std::vector<std::string>>* observed;
  if constexpr (file)
    observed = &exclusionFacts(command.facts, GetFileExclusions{request.volume, Session::Next});
  else
    observed = &command.facts.next.registryExclusions;
  if (request.action == ExclusionAction::Clear) {
    const auto& entries = command.require(*observed, "Next exclusion list");
    // Validate the complete plan before its first mutation.
    for (const auto& entry : entries) {
      auto remove = request;
      remove.action = ExclusionAction::Remove;
      if constexpr (file)
        remove.path = entry;
      else
        remove.key = entry;
      if (const auto failure = requestInputFailure(Request{remove})) command.fail(failure->kind, failure->message);
    }
    for (const auto& entry : entries) {
      auto remove = request;
      remove.action = ExclusionAction::Remove;
      if constexpr (file)
        remove.path = entry;
      else
        remove.key = entry;
      (void)command.send(remove);
    }
    return;
  }
  if (*observed) {
    const auto& target = [&]() -> const std::string& {
      if constexpr (file)
        return request.path;
      else
        return request.key;
    }();
    const bool present = std::ranges::any_of(**observed, [&](const auto& entry) { return equalAsciiInsensitive(entry, target); });
    if (present == (request.action == ExclusionAction::Add)) return;
  }
  (void)command.send(request);
}
void authorizeAllVolumeProtection(const Operation& command, const Request& request) {
  if (const auto& failure = command.facts.refreshFailure) throw Error(writeBlockedByRefreshFailure(*failure));
  command.checkDispatch(request);
  (void)command.require(command.facts.administrator, "administrator status");
  (void)command.require(command.facts.runtime.horm, "HORM status");
}

Response setAllVolumeProtection(const Uwf& system, const Operation& command, const Request& request, const bool protect) {
  authorizeAllVolumeProtection(command, request);
  auto scope = projectAllVolumeProtection(command.facts, protect);
  const auto* scopeVolumes = scope.confirmedVolumes();
  if (!scopeVolumes) throw Error(*scope.failure);
  if (protect && scopeVolumes->empty()) command.fail(ErrorKind::Unavailable, "The complete volume protection scope is empty");
  Response response = Response::success(AllVolumeProtectionResult{});
  auto& result = std::get<AllVolumeProtectionResult>(response.value);
  auto appendFailure = [&](const Failure& failure) {
    if (!response.failure) {
      response.failure = failure;
    } else {
      auto& diagnostics = response.failure->diagnostics;
      diagnostics.insert(diagnostics.end(), failure.diagnostics.begin(), failure.diagnostics.end());
      diagnostics.push_back({{}, operationName(request), 0, failure.message});
    }
  };
  try {
    UwfStateSnapshot latest;
    bool stateMayHaveChanged = false;
    for (auto volume : *scopeVolumes) {
      if (command.context.stop.stop_requested()) command.fail(ErrorKind::Canceled, "UWF operation canceled before dispatch");
      // A setter can refresh the whole Next inventory. Keep the original targets and use their latest published values.
      if (stateMayHaveChanged) {
        latest = system.stateSnapshot();
        const Context context{command.context.stop, latest.get()};
        authorizeAllVolumeProtection(Operation(system, context), request);
        if (const auto rejected = requestAdmissionFailure(request, *latest)) throw Error(rejected->failure());
        stateMayHaveChanged = false;
      }
      if (latest) volume = projectNextVolumeProtection(*latest, volume.volume);
      AllVolumeProtectionItemResult item;
      item.volume = volume.volume;
      item.before = volume.nextProtected;
      item.failure = volume.failure;
      if (!item.failure && item.before != protect) {
        const Context context{command.context.stop, latest ? latest.get() : &command.facts};
        Operation setter(system, context);
        stateMayHaveChanged = true;
        try {
          (void)setter.send(SetVolume{volume.volume, VolumeProperty::Protected, protect, {}, std::nullopt});
          item.effect = setter.effect;
          item.attempts = std::move(setter.attempts);
        } catch (const Error& error) {
          item.failure = error.failure();
          item.effect = item.failure->effect;
          item.attempts = error.attempts();
        }
        response.warnings.insert(response.warnings.end(), setter.warnings.begin(), setter.warnings.end());
      }
      if (item.failure)
        appendFailure(*item.failure);
      else
        item.confirmedProtection = protect;
      response.effect = combineEffects(response.effect, item.effect);
      const bool canceled = item.failure && item.failure->kind == ErrorKind::Canceled;
      result.items.push_back(std::move(item));
      if (canceled) break;
    }
  } catch (const Error& error) {
    if (result.items.empty()) throw;
    result.batchFailure = error.failure();
    appendFailure(error.failure());
  }
  if (response.failure) response.failure->effect = response.effect;
  return response;
}
}  // namespace

compat::Capability probeUwfOperation(const compat::UwfTransport& downstream, const compat::Request& request, const compat::Context& context) {
  using namespace compat;
  if (const auto failure = requestInputFailure(request)) return {Support::Unsupported, failure->message};
  if (std::visit([]<class R>(const R&) { return isAllVolumeProtectionRequest<R>; }, request)) return {Support::Supported, {}};
  if (const auto* number = std::get_if<SetNumber>(&request); number && number->property == NumberProperty::OverlayFlags)
    return {Support::Unsupported, "Change one overlay option instead of writing raw flags"};
  if (std::holds_alternative<FindFileExclusion>(request) || std::holds_alternative<FindRegistryExclusion>(request)) return {Support::Supported, {}};
  if (const auto* setter = std::get_if<SetBoolean>(&request);
      setter && setter->property == BooleanProperty::OverlayCommit && context.facts && fullCommitAlreadyRequested(*context.facts))
    return {Support::Supported, {}};
  if (const auto* boolean = std::get_if<GetBoolean>(&request)) {
    if (boolean->property == BooleanProperty::RegistryChangesAlwaysPersisted) return {Support::Supported, {}};
    if (boolean->property == BooleanProperty::OverlayCommit) {
      if (!context.facts || !context.facts->current.filterEnabled) return {Support::Unavailable, "The shared UWF state has no Current filter state"};
      if (!context.facts->refreshFailure && context.facts->current.filterEnabled == false) return {Support::Supported, {}};
    }
  }
  if (std::holds_alternative<SetOverlayOption>(request)) return downstream.probe(SetNumber{NumberProperty::OverlayFlags, 0});
  auto primitive = request;
  if (auto* setter = std::get_if<SetVolume>(&primitive)) *setter = volumePropertyWrite(*setter);
  if (auto* file = std::get_if<EditFileExclusion>(&primitive); file && file->action == ExclusionAction::Clear) file->action = ExclusionAction::Remove;
  if (auto* registry = std::get_if<EditRegistryExclusion>(&primitive); registry && registry->action == ExclusionAction::Clear)
    registry->action = ExclusionAction::Remove;
  auto support = downstream.probe(primitive);
  std::visit(
      [&](const auto& operation) {
        using R = std::decay_t<decltype(operation)>;
        if constexpr (std::is_same_v<R, CreateSwapfile> || std::is_same_v<R, SetVolume>) {
          if (!context.facts) return;
          if (const auto registration = requiredVolumeRegistration(operation, volumePresence(context.facts->next, operation.volume))) {
            for (const auto& step : volumeRegistrationSteps(operation, *registration)) {
              if (support.support == Support::Unsupported || support.support == Support::Unavailable) break;
              support = combineCapability(std::move(support), downstream.probe(step));
            }
          }
        }
      },
      request);
  return support;
}

compat::Response executeAdmittedUwfOperation(const compat::Uwf& system, const compat::UwfTransport& downstream, const compat::Request& request,
                                             const compat::Context& context) {
  using namespace compat;
  if (context.stop.stop_requested()) return Response::fail(ErrorKind::Canceled, "UWF operation canceled before dispatch");
  Operation command(downstream, context);
  try {
    return std::visit(
        [&](const auto& operation) -> Response {
          using R = std::decay_t<decltype(operation)>;
          const auto& facts = command.facts;
          if constexpr (std::is_same_v<R, GetAllProtected> || std::is_same_v<R, GetAllUnprotected>) {
            auto observation = projectAllVolumeProtection(facts, std::is_same_v<R, GetAllProtected>);
            auto failure = observation.failure;
            return {std::move(observation), std::move(failure), Effect::None, {}};
          } else if constexpr (std::is_same_v<R, ProtectAll> || std::is_same_v<R, UnprotectAll>) {
            return setAllVolumeProtection(system, command, request, std::is_same_v<R, ProtectAll>);
          } else if constexpr (std::is_same_v<R, GetBoolean>) {
            if (operation.property == BooleanProperty::RegistryChangesAlwaysPersisted) {
              if (!command.require(facts.current.filterEnabled, "Current filter state")) return Response::success(true);
              const auto& id = command.require(facts.systemVolumeId, "system volume identity");
              if (volumePresence(facts.current, id) == false) return Response::success(true);
              const auto* volume = findVolumeFacts(facts.current, id);
              if (!volume) command.fail(ErrorKind::Unavailable, "The shared UWF state has no system-volume protection");
              return Response::success(!command.require(volume->protectedVolume, "system-volume protection"));
            }
            if (operation.property == BooleanProperty::OverlayCommit && !facts.refreshFailure &&
                !command.require(facts.current.filterEnabled, "Current filter state"))
              return Response::success(false);
            return command.send(operation);
          } else if constexpr (std::is_same_v<R, GetOverlayUsage>) {
            if (!facts.refreshFailure && facts.current.filterEnabled == false) return Response::success(OverlayUsage{});
            auto response = command.send(operation);
            const auto& usage = std::get<OverlayUsage>(response.value);
            if (isOverlayUsageSampleUnconfirmed(facts, usage)) {
              auto failure = unconfirmedOverlayUsageFailure();
              command.fail(failure.kind, std::move(failure.message));
            }
            if (nextOverlayUsageValidationFact(facts, usage)) {
              // Direct-read callers (such as CLI) may query GetOverlayUsage without
              // a prior full refreshState(). Lazily fetch only the missing Current
              // facts required by OverlayPolicy so every entry point receives
              // one authoritative adjudication.
              UwfStateFacts localFacts = facts;
              std::optional<Request> previousOp;
              for (int attempt = 0; attempt < 3; ++attempt) {
                const auto missing = nextOverlayUsageValidationFact(localFacts, usage);
                if (!missing || missing == previousOp) break;
                previousOp = missing;
                if (context.stop.stop_requested()) command.fail(ErrorKind::Canceled, "UWF operation canceled before dispatch");
                Response factReply;
                try {
                  factReply = downstream.execute(*missing, context);
                } catch (const Error& error) {
                  command.attempts.insert(command.attempts.end(), error.attempts().begin(), error.attempts().end());
                  if (error.failure().kind == ErrorKind::Canceled) throw Error(error.failure(), command.attempts);
                  break;
                } catch (...) {
                  break;
                }
                command.attempts.insert(command.attempts.end(), factReply.attempts.begin(), factReply.attempts.end());
                command.warnings.insert(command.warnings.end(), factReply.warnings.begin(), factReply.warnings.end());
                if (factReply.failure && factReply.failure->kind == ErrorKind::Canceled) throw Error(*factReply.failure, command.attempts);
                if (!factReply.succeeded()) break;
                (void)recordUwfState(localFacts, *missing, factReply);
                if (isOverlayUsageSampleUnconfirmed(localFacts, usage)) {
                  auto failure = unconfirmedOverlayUsageFailure();
                  command.fail(failure.kind, std::move(failure.message));
                }
              }
            }
            response.attempts = command.attempts;
            response.warnings = command.warnings;
            return response;
          } else if constexpr (std::is_same_v<R, FindFileExclusion> || std::is_same_v<R, FindRegistryExclusion>) {
            const std::optional<std::vector<std::string>>* list;
            const std::string* target;
            if constexpr (std::is_same_v<R, FindFileExclusion>) {
              list = &exclusionFacts(facts, GetFileExclusions{operation.volume, operation.session});
              target = &operation.path;
            } else {
              list = &sessionFacts(facts, operation.session).registryExclusions;
              target = &operation.key;
            }
            const auto& entries = command.require(*list, "exclusion list");
            return Response::success(std::ranges::any_of(entries, [&](const auto& entry) { return equalAsciiInsensitive(entry, *target); }));
          } else if constexpr (std::is_same_v<R, SetBoolean> || std::is_same_v<R, SetNumber> || std::is_same_v<R, SetOverlayOption> ||
                               std::is_same_v<R, SetVolume> || std::is_same_v<R, CreateSwapfile>) {
            run(command, operation);
            return command.success();
          } else if constexpr (std::is_same_v<R, AddVolume>) {
            command.requireRegistrationEligibility(operation.volume);
            return command.send(operation);
          } else if constexpr (std::is_same_v<R, EditFileExclusion> || std::is_same_v<R, EditRegistryExclusion>) {
            editExclusion(command, operation);
            return command.success();
          } else if constexpr (std::is_same_v<R, CommitFile> || std::is_same_v<R, CommitFileDeletion>) {
            command.fileIdentity(operation.volume, std::is_same_v<R, CommitFileDeletion>);
            command.validateFileObservation(request, operation.volume);
            return command.send(operation);
          } else if constexpr (std::is_same_v<R, ResetSettings>) {
            (void)command.require(facts.capturedSettingsAvailable, "captured UWF defaults");
            return command.send(operation);
          } else {
            return command.send(operation);
          }
        },
        request);
  } catch (const Error& error) {
    auto failure = error.failure();
    failure.effect = combineEffects(command.effect, failure.effect);
    auto response = Response::fail(std::move(failure));
    response.attempts = error.attempts();
    response.warnings = std::move(command.warnings);
    return response;
  } catch (const std::exception& error) {
    return Response::fail(ErrorKind::Failed, error.what(), command.effect, {}, command.readCompletion);
  } catch (...) {
    return Response::fail(ErrorKind::Failed, "UWF operation composition failed", command.effect, {}, command.readCompletion);
  }
}
}  // namespace uwf::app
