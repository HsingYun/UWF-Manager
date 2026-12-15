// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/uwf/adapters/UwfReadState.h"

#include <algorithm>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>

#include "application/overlay/contracts/OverlayFilesTypes.h"
#include "application/uwf/adapters/UwfCall.h"
#include "application/volumes/contracts/VolumeRepository.h"
#include "domain/uwf/policies/CompatPolicies.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/RequestAdmissionRules.h"
#include "foundation/paths/DriveLetter.h"

namespace uwf::app {
namespace {
template <class Fn>
class ScopeRollback {
 public:
  explicit ScopeRollback(Fn restore) : m_restore(std::move(restore)) {}
  ScopeRollback(const ScopeRollback&) = delete;
  ScopeRollback& operator=(const ScopeRollback&) = delete;
  ~ScopeRollback() {
    if (!m_active) return;
    try {
      m_restore();
    } catch (...) {
    }
  }
  void runNow() {
    if (!m_active) return;
    m_active = false;
    m_restore();
  }
  void dismiss() noexcept { m_active = false; }

 private:
  Fn m_restore;
  bool m_active = true;
};

void checkStartupCanceled(const compat::Context& context) {
  if (context.stop.stop_requested()) throw compat::Error({compat::ErrorKind::Canceled, compat::Effect::None, "Initial UWF refresh canceled", {}});
}
struct PhysicalMounts {
  std::map<std::string, std::vector<const core::VolumeInfo*>> byId;
  bool identitiesComplete = true;
};
PhysicalMounts physicalMounts(const std::vector<core::VolumeInfo>& volumes) {
  PhysicalMounts mounts;
  for (const auto& physical : volumes) {
    const auto id = compat::parseVolumeId(physical.volumeName);
    if (id) mounts.byId[*id].push_back(&physical);
    if (physical.identityReadFailed || (!id && !physical.volumeName.empty())) mounts.identitiesComplete = false;
  }
  return mounts;
}
enum class TargetRetention { RefreshSeed, Published };

void publishPhysicalMounts(compat::UwfStateFacts& state, const PhysicalMounts& mounts, const TargetRetention retention) {
  // Absence is conclusive only if every drive's identity lookup completed.
  const std::optional<std::vector<std::string>> unmatched =
      mounts.identitiesComplete ? std::optional<std::vector<std::string>>{std::vector<std::string>{}} : std::nullopt;
  if (mounts.identitiesComplete) {
    // Prune targets confirmed unmounted and absent from both UWF sessions so
    // unplugged removable volumes do not accumulate or get re-queried on partial
    // refreshes. After refreshState completes, retain volumes confirmed online by
    // the physical volume protection inventory (such as folder-mounted or
    // letterless fixed volumes absent from logical-drive enumeration).
    const bool keepObservedOnline = retention == TargetRetention::Published;
    const auto* protectScope = keepObservedOnline ? compat::knownProtectScope(state.runtime) : nullptr;
    const auto inProtectScope = [&](const std::string& id) {
      return protectScope && std::ranges::any_of(*protectScope, [&](const auto& member) { return compat::parseVolumeId(member) == id; });
    };
    std::erase_if(state.targets, [&](const auto& entry) {
      const auto& id = entry.first;
      if (mounts.byId.contains(id) || state.systemVolumeId == id) return false;
      if (keepObservedOnline && (entry.second.volumeEligibility.has_value() || inProtectScope(id))) return false;
      return state.current.volumes.presence(id) == false && state.next.volumes.presence(id) == false;
    });
  }
  for (auto& [id, target] : state.targets) {
    (void)id;
    target.physicalDriveLetters = unmatched;
  }
  for (const auto* session : {&state.current, &state.next}) {
    if (!session->volumes) continue;
    for (const auto& [id, _] : *session->volumes.present()) state.targets[id].physicalDriveLetters = unmatched;
  }
  for (const auto& [id, aliases] : mounts.byId) {
    std::vector<std::string> letters;
    for (const auto* alias : aliases) {
      const auto letter = drive::normalize(alias->driveLetter);
      if (!letter.empty() && std::ranges::find(letters, letter) == letters.end()) letters.push_back(letter);
    }
    std::ranges::sort(letters);
    state.targets[id].physicalDriveLetters = std::move(letters);
  }
}
void publishPhysicalEligibility(compat::UwfStateFacts& state, const PhysicalMounts& mounts, const bool onlyIfMissing) {
  for (const auto& [id, aliases] : mounts.byId) {
    auto& target = state.targets[id];
    if (onlyIfMissing && target.volumeEligibility) continue;
    const auto& physical = *aliases.front();
    if (physical.physical.fixedMedia && physical.physical.supportedBus) {
      const bool fixed = *physical.physical.fixedMedia;
      const bool eligible = fixed && *physical.physical.supportedBus;
      // With Current UWF active, the driver's volume state is an additional
      // registration constraint. Host media/bus facts cannot override it.
      if (!eligible || state.current.filterEnabled == false) target.volumeEligibility = compat::VolumeAdmission{fixed, eligible};
    }
  }
}
OverlayPolicyFailure policyObservationFailure(const compat::Failure& failure, const OverlayProperty node) {
  return {.origin = overlayPolicyFailureOrigin(failure.kind),
          .kind = uwfFailureKind(failure.kind),
          .node = node,
          .operation = "ReadOverlayProperty",
          .message = failure.message,
          .diagnostics = uwfDiagnostics(compat::Error(failure)),
          .effect = uwfWriteEffect(failure.effect)};
}

class UwfOverlayUsageReader final : public OverlayUsageReader {
 public:
  explicit UwfOverlayUsageReader(std::shared_ptr<compat::Uwf> system) : m_system(std::move(system)) {
    if (!m_system) throw std::invalid_argument("UWF compatibility service is required");
  }
  OverlayUsageState read() const override {
    const auto state = m_system->stateSnapshot();
    if (!requireObservedFact(state->current.filterEnabled, "The global Current filter state is unavailable")) return OverlayUsageDisabled{};
    const auto usage = callUwf(*m_system, compat::GetOverlayUsage{}, {{}, state.get()});
    const auto type = requireObservedFact(state->current.overlayType, "The global Current overlay type is unavailable");
    const core::OverlayRuntime runtime{.availableSpaceMb = usage.availableMb, .currentConsumptionMb = usage.consumptionMb};
    const core::OverlayConfig config{
        .type = overlayTypeFromUwf(type),
        .maximumSizeMb = requireObservedFact(state->current.maximumOverlaySize, "The global Current overlay capacity is unavailable"),
        .warningThresholdMb = requireObservedFact(state->runtime.warningThreshold, "The global warning threshold is unavailable"),
        .criticalThresholdMb = requireObservedFact(state->runtime.criticalThreshold, "The global critical threshold is unavailable")};
    return OverlayUsageEnabled{runtime, config};
  }

 private:
  std::shared_ptr<compat::Uwf> m_system;
};
}  // namespace

OverlayPolicyFailureOrigin overlayPolicyFailureOrigin(const compat::ErrorKind kind) noexcept {
  switch (kind) {
    case compat::ErrorKind::Unavailable:
    case compat::ErrorKind::Canceled:
      return OverlayPolicyFailureOrigin::Transport;
    case compat::ErrorKind::Conflict:
      return OverlayPolicyFailureOrigin::Conflict;
    case compat::ErrorKind::Protocol:
      return OverlayPolicyFailureOrigin::Protocol;
    default:
      return OverlayPolicyFailureOrigin::Provider;
  }
}

OverlayPolicySnapshot publishedOverlayPolicy(const compat::UwfStateFacts& state) {
  OverlayPolicySnapshot result;
  const auto project = [](const compat::SessionStateFacts& source, OverlayPolicySession& target, const OverlayProperty flagsNode) {
    target.filterEnabled.setValue(source.filterEnabled);
    target.overlayType.setValue(source.overlayType);
    if (const auto value = source.overlayFlags.completeValue())
      target.flags.setValue(OverlayFlags{*value});
    else if (source.overlayFlags.isUnsupported())
      target.flags = PolicyObservation<OverlayFlags>::unsupported();
    else if (const auto* issueFailure = source.overlayFlags.failure())
      target.flags = PolicyObservation<OverlayFlags>::failed(policyObservationFailure(*issueFailure, flagsNode));
  };
  project(state.current, result.current, OverlayProperty::CurrentOverlayFlags);
  project(state.next, result.next, OverlayProperty::NextOverlayFlags);
  if (const auto value = state.runtime.resetState.observedValue())
    result.resetPersistentState.setValue(*value);
  else if (state.runtime.resetState.isUnsupported())
    result.resetPersistentState = PolicyObservation<std::int64_t>::unsupported();
  else if (const auto* issueFailure = state.runtime.resetState.failure())
    result.resetPersistentState = PolicyObservation<std::int64_t>::failed(policyObservationFailure(*issueFailure, OverlayProperty::ResetPersistentState));
  result.transportAvailable = !state.refreshFailure && (result.current.filterEnabled.isAvailable() || result.next.filterEnabled.isAvailable() ||
                                                        result.current.flags.isAvailable() || result.next.flags.isAvailable());
  return result;
}

void publishUwfPhysicalState(compat::UwfStateFacts& state, const std::vector<core::VolumeInfo>& volumes) {
  const auto mounts = physicalMounts(volumes);
  publishPhysicalMounts(state, mounts, TargetRetention::Published);
  publishPhysicalEligibility(state, mounts, false);
}

compat::Response refreshUwfStateWithPhysicalInventory(const compat::Uwf& system, const std::vector<core::VolumeInfo>& volumes, const compat::Context& context) {
  if (context.stop.stop_requested()) return compat::Response::fail(compat::ErrorKind::Canceled, "UWF state refresh canceled");
  return compat::synchronizedUwf(system, [&] {
    if (context.stop.stop_requested()) return compat::Response::fail(compat::ErrorKind::Canceled, "UWF state refresh canceled");
    const auto mounts = physicalMounts(volumes);
    // Seed physical mount GUIDs before refreshState so partial-inventory
    // reconciliation in readUwfState checks every physical volume on the very
    // first refresh (including CommitRuntime refreshes). On failure or
    // exception, restore prior targets while keeping the refreshFailure /
    // componentAvailable verdict.
    auto priorTargets = system.state().targets;
    ScopeRollback rollback{[&] {
      auto failed = system.state();
      failed.targets = std::move(priorTargets);
      system.updateState(std::move(failed));
    }};
    {
      auto seeded = system.state();
      publishPhysicalMounts(seeded, mounts, TargetRetention::RefreshSeed);
      system.updateState(std::move(seeded));
    }
    auto result = system.refreshState(context);
    if (result.failure) {
      rollback.runNow();
      return result;
    }
    rollback.dismiss();
    auto state = system.state();
    publishPhysicalMounts(state, mounts, TargetRetention::Published);
    if (std::holds_alternative<std::monostate>(state.runtime.protectScope)) publishPhysicalEligibility(state, mounts, true);
    system.updateState(std::move(state));
    return result;
  });
}

void initializeUwfState(const compat::Uwf& system, const VolumeRepository& volumes, const compat::Context& context) {
  checkStartupCanceled(context);
  std::optional<std::vector<core::VolumeInfo>> physical;
  try {
    physical = volumes.read(context.stop);
  } catch (const std::exception&) {
    // Desktop refresh reports inventory failures. Console operations can still
    // read UWF configuration and report unavailable admission for a target.
  }
  checkStartupCanceled(context);
  if (physical)
    (void)refreshUwfStateWithPhysicalInventory(system, *physical, context);
  else
    (void)system.refreshState(context);
  checkStartupCanceled(context);
}

core::OverlayType overlayTypeFromUwf(const std::uint32_t type) {
  const auto observed = core::overlayTypeFromValue(type);
  if (observed != core::OverlayType::Unknown) return observed;
  throwUwfOperationError(compat::Error({compat::ErrorKind::Protocol, compat::Effect::None, "UWF returned an unsupported overlay type", {}}));
}

UwfCapability resolveUwfCapability(const compat::Uwf& system, const bool ignorePublished) {
  if (!ignorePublished) {
    if (const auto available = system.stateSnapshot()->componentAvailable) return *available ? UwfCapability::Available : UwfCapability::Unavailable;
  }
  const auto capability = system.probe(compat::GetBoolean{compat::BooleanProperty::FilterEnabled});
  if (capability.support == compat::Support::Unsupported) return UwfCapability::Unavailable;
  // An available entry point does not guarantee a successful snapshot read.
  return UwfCapability::Available;
}

core::VolumeRecord publishedVolumeRecord(const std::string& id, const compat::VolumeStateFacts& volume, std::optional<std::string> physicalDriveLetter) {
  return {.volumeName = "Volume{" + compat::normalizeVolumeId(id) + '}',
          .driveLetter = volume.driveLetter.value_or(std::string{}),
          .isProtected = requireObservedFact(volume.protectedVolume, "Published UWF state has no volume protection"),
          .binding = requireObservedFact(volume.bindByDriveLetter, "Published UWF state has no volume binding") ? core::VolumeBinding::DriveLetter
                                                                                                                : core::VolumeBinding::VolumeId,
          .physicalDriveLetter = std::move(physicalDriveLetter)};
}

std::string toUwfFilePath(const std::string& path, const std::string& driveLetter) {
  const auto split = drive::split(path);
  if (!split.letter.empty() && split.letter != drive::normalize(driveLetter)) throw std::invalid_argument("The file path belongs to a different volume");
  // A volume-relative pattern can carry the extended-path marker as raw data.
  // Only a recognized drive prefix belongs to display/routing syntax.
  return split.letter.empty() ? path : split.rest;
}

core::UwfSnapshot publishedUwfSnapshot(const compat::UwfStateFacts& state, const UwfCapability capability, const bool elevated,
                                       const compat::OverlayUsage usage) {
  core::UwfSnapshot result;
  result.elevated = elevated;
  if (capability == UwfCapability::Unavailable) {
    result.unavailableReason = "UWF is not registered";
    return result;
  }
  const auto mode = compat::configurationModeState(state);
  result.runtime = {.availableSpaceMb = usage.availableMb,
                    .currentConsumptionMb = usage.consumptionMb,
                    .romDisposition = mode.runtime.romDisposition,
                    .fullCommit = mode.runtime.fullCommit,
                    .hormEnabled = mode.runtime.hormEnabled,
                    .currentOverlayFlags = mode.runtime.overlayFlags,
                    .systemVolumeProtected = mode.systemVolumeProtected};
  const auto warning = requireObservedFact(state.runtime.warningThreshold, "Published UWF state has no warning threshold");
  const auto critical = requireObservedFact(state.runtime.criticalThreshold, "Published UWF state has no critical threshold");
  for (const auto session : {compat::Session::Current, compat::Session::Next}) {
    const auto& source = session == compat::Session::Current ? state.current : state.next;
    auto& target = session == compat::Session::Current ? result.current : result.next;
    target.servicingEnabled = source.servicingEnabled;
    target.filter.enabled = requireObservedFact(source.filterEnabled, "Published UWF state has no filter state");
    target.overlay = {.type = overlayTypeFromUwf(requireObservedFact(source.overlayType, "Published UWF state has no overlay type")),
                      .maximumSizeMb = requireObservedFact(source.maximumOverlaySize, "Published UWF state has no overlay capacity"),
                      .warningThresholdMb = warning,
                      .criticalThresholdMb = critical};
    if (!source.volumes) throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "Published UWF volume inventory is incomplete");
    target.volumeInventoryComplete = source.volumes.complete();
    target.confirmedAbsentVolumes = source.volumes.absent();
    for (const auto& [id, volume] : *source.volumes.present()) {
      // Configured GUIDs remain distinct even when their saved letters overlap or
      // are absent from a partial WMI enumeration. Consumers select physical mounts.
      const auto& record = target.volumes.emplace_back(publishedVolumeRecord(id, volume, compat::resolvedPhysicalDriveLetter(state, id, volume.driveLetter)));
      auto& paths = target.fileExclusions[record.volumeName];
      // Native, WMI and CSP expose the original per-volume patterns. A pattern
      // that resembles a complete GUID path is still literal provider data;
      // consumers add their own explicit address shell without losing it.
      for (const auto& path : requireObservedFact(volume.fileExclusions, "Published UWF state has no file exclusions"))
        if (!path.empty()) paths.push_back(path);
    }
    // Preserve unknown persistence observations (e.g. CSP-only Next or WMI-less hosts) to editing and display boundaries.
    target.persistDomainSecretKey = source.persistDomainSecretKey;
    target.persistTSCAL = source.persistTscal;
    for (const auto& key : requireObservedFact(source.registryExclusions, "Published UWF state has no registry exclusions"))
      if (!key.empty()) target.registryExclusions.push_back(key);
  }
  result.uwfAvailable = true;
  core::sortSnapshot(result);
  return result;
}

std::shared_ptr<OverlayUsageReader> uwfOverlayUsageReader(std::shared_ptr<compat::Uwf> system) {
  return std::make_shared<UwfOverlayUsageReader>(std::move(system));
}

compat::UwfStateSnapshot confirmSessionVolume(const compat::Uwf& system, std::string volume, const compat::Session session, const bool requireWritable,
                                              const std::stop_token stop) {
  const auto readState = [&] {
    auto snapshot = system.stateSnapshot();
    if (requireWritable && snapshot->refreshFailure) throwUwfOperationError(compat::Error(compat::writeBlockedByRefreshFailure(*snapshot->refreshFailure)));
    return snapshot;
  };
  const auto sessionOf = [session](const compat::UwfStateFacts& facts) -> const compat::SessionStateFacts& {
    return session == compat::Session::Current ? facts.current : facts.next;
  };
  const auto id = compat::normalizeVolumeId(volume);
  auto state = readState();
  if (state->refreshFailure || !sessionOf(*state).volumes || sessionOf(*state).volumes.complete() || sessionOf(*state).volumes.presence(id).has_value())
    return state;
  return compat::synchronizedUwf(system, [&] {
    auto locked = readState();
    if (locked->refreshFailure || !sessionOf(*locked).volumes || sessionOf(*locked).volumes.complete() || sessionOf(*locked).volumes.presence(id).has_value())
      return locked;
    const auto prior = *locked;
    const auto vol = system.execute(compat::GetVolume{id, session}, {stop});
    if (!vol.succeeded()) return system.stateSnapshot();
    ScopeRollback rollback{[&] { system.updateState(prior); }};
    const auto exclusions = system.execute(compat::GetFileExclusions{id, session}, {stop});
    if (!exclusions.succeeded()) {
      rollback.runNow();
      return system.stateSnapshot();
    }
    rollback.dismiss();
    return system.stateSnapshot();
  });
}

QVector<OverlayFileEntry> loadUwfOverlayFiles(const compat::Uwf& system, const QString& volumeGuid, const std::stop_token stopToken) {
  if (stopToken.stop_requested()) return {};
  const auto volumeId = compat::parseVolumeId(volumeGuid.toStdString());
  if (!volumeId) throw std::invalid_argument("Overlay enumeration requires a complete volume GUID");
  const auto state = confirmSessionVolume(system, *volumeId, compat::Session::Current, false, stopToken);
  if (stopToken.stop_requested()) return {};
  if (!state->current.volumes)
    throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global Current volume inventory is unavailable");
  const auto present = state->current.volumes.presence(*volumeId);
  if (!present)
    throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The requested volume presence in the Current inventory is unavailable");
  if (!*present) throw std::invalid_argument("The requested volume is not present in the Current inventory");
  std::vector<compat::OverlayFile> files;
  try {
    files = compat::call(system, compat::GetOverlayFiles{*volumeId}, {stopToken, state.get()});
  } catch (const compat::Error& error) {
    if (error.failure().readCompletion == compat::ReadCompletion::Unknown) throw OverlayFilesQueryUncertain(uwfDiagnostics(error));
    throwUwfOperationError(error);
  } catch (const std::exception& error) {
    throw OverlayFilesQueryUncertain(error.what());
  } catch (...) {
    throw OverlayFilesQueryUncertain("The enumeration client failed without completion evidence");
  }
  if (stopToken.stop_requested()) return {};
  if (files.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) throw std::length_error("overlay file count exceeds the UI model capacity");
  QVector<OverlayFileEntry> result;
  result.reserve(static_cast<int>(files.size()));
  for (const auto& file : files) result.append({QString::fromStdString(file.path), {}, false, false, static_cast<qulonglong>(file.bytes)});
  return result;
}

}  // namespace uwf::app
