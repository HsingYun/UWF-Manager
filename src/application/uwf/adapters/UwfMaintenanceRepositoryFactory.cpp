// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/uwf/adapters/UwfMaintenanceRepositoryFactory.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "application/staging/policy/AutomaticCommitPolicy.h"
#include "application/uwf/adapters/UwfCall.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "domain/uwf/contracts/UwfStateFacts.h"
#include "domain/uwf/policies/CommitPolicy.h"
#include "domain/uwf/policies/CompatPolicies.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/ExclusionPolicy.h"
#include "domain/uwf/policies/RequestAdmissionRules.h"
#include "foundation/paths/DriveLetter.h"
#include "foundation/text/Utf8.h"

namespace uwf::app {
namespace {
CommitRequirement requireIndividualCommitMode(const compat::UwfStateFacts& state, const bool allowFullCommitRegistry = false) {
  const auto mode = compat::individualCommitState(state);
  const auto runtimeMode = core::evaluateCommitRuntimeMode(mode);
  switch (runtimeMode) {
    case core::CommitRuntimeMode::Normal:
    case core::CommitRuntimeMode::OverlayFlagsUnsupported:
      return CommitRequirement::requiresUwfCommit(core::exclusionsBypassWrites(runtimeMode));
    case core::CommitRuntimeMode::HormActive:
      throw OperationError(std::make_error_code(std::errc::permission_denied), "File and registry commits are unavailable while HORM is active.");
    case core::CommitRuntimeMode::FullCommitActive:
      if (allowFullCommitRegistry) return CommitRequirement::requiresUwfCommit(false);
      throw OperationError(std::make_error_code(std::errc::permission_denied),
                           core::effectiveReadOnlyMedia(mode) == true
                               ? "File and registry commits are unavailable while Read-Only Media mode is active."
                               : "Full volume commit mode is active; individual file and registry commits are unavailable.");
    case core::CommitRuntimeMode::ReadOnlyMediaActive:
      throw OperationError(std::make_error_code(std::errc::permission_denied),
                           "File and registry commits are unavailable while Read-Only Media mode is active.");
    case core::CommitRuntimeMode::Unknown:
      if (!mode.hormEnabled) throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global HORM state is unavailable");
      if (mode.overlayFlags.isUnsupported())
        throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global FullCommit or ROM disposition state is unavailable");
      if (mode.overlayFlags.isUnknown())
        throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global Current overlay flags are unavailable");
      throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global ROM disposition is unavailable");
  }
  throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global commit runtime mode is unavailable");
}

bool volumeProtected(const compat::UwfStateFacts& state, const std::string& volume) {
  const auto observed = compat::volumeProtection(state.current, volume);
  if (!observed) throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global Current volume protection is unavailable");
  return *observed;
}

compat::UwfStateSnapshot stateForWrite(const compat::Uwf& system) {
  auto state = system.stateSnapshot();
  if (state->refreshFailure) throwUwfOperationError(compat::Error(compat::writeBlockedByRefreshFailure(*state->refreshFailure)));
  return state;
}

CommitRequirement individualCommitRequirement(const compat::Uwf& system, const std::string* fileVolume = nullptr, const bool registryDeletion = false) {
  auto state = stateForWrite(system);
  if (!requireObservedFact(state->current.filterEnabled, "The global Current filter state is unavailable")) return CommitRequirement::alreadyPersistent();
  const std::string volume = fileVolume ? *fileVolume : requireObservedFact(state->systemVolumeId, "The global system volume identity is unavailable");
  state = confirmSessionVolume(system, volume, compat::Session::Current, true);
  if (!volumeProtected(*state, volume)) return CommitRequirement::alreadyPersistent();
  return requireIndividualCommitMode(*state, registryDeletion);
}
bool isCoveredByRegistryManagementExclusions(const compat::SessionStateFacts& session, const std::string_view key) {
  if (!session.registryExclusions) return false;
  const auto target = utf8ToUtf16(key);
  if (!target) return false;
  return std::ranges::any_of(*session.registryExclusions, [&](const auto& entry) {
    const auto pattern = utf8ToUtf16(entry);
    return pattern && core::registryManagementSkipsCommit(*pattern, *target);
  });
}
bool isCoveredByFileManagementExclusions(const compat::SessionStateFacts& session, const std::string& volumeId, const std::string_view relativePath) {
  const auto* volume = compat::findVolumeFacts(session, volumeId);
  if (!volume || !volume->fileExclusions) return false;
  const auto target = utf8ToUtf16(relativePath);
  if (!target) return false;
  return std::ranges::any_of(*volume->fileExclusions, [&](const auto& entry) {
    const auto pattern = utf8ToUtf16(entry);
    return pattern && core::fileExclusionEffects(*pattern, *target).managementSkipsCommit;
  });
}

class VolumeTarget final : public UwfVolumeTarget {
 public:
  VolumeTarget(std::shared_ptr<compat::Uwf> system, const std::string& id, const compat::VolumeStateFacts& volume,
               std::optional<std::string> physicalDriveLetter)
      : m_system(std::move(system)),
        m_id(id),
        m_knownDriveLetter(physicalDriveLetter ? physicalDriveLetter : volume.driveLetter),
        m_volume(publishedVolumeRecord(id, volume, std::move(physicalDriveLetter))) {}
  const core::VolumeRecord& volume() const override { return m_volume; }
  std::vector<std::string> exclusions() const override {
    const auto state = m_system->stateSnapshot();
    const auto* found = compat::findVolumeFacts(state->current, m_id);
    if (!found) throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global file exclusion target is unavailable");
    return requireObservedFact(found->fileExclusions, "The global file exclusions are unavailable");
  }
  WriteEffect commitFile(const std::string& path) const override {
    const auto rel = relativePath(path);
    return compat::synchronizedUwf(*m_system, [&] {
      auto state = stateForWrite(*m_system);
      if (requireObservedFact(state->current.filterEnabled, "The global Current filter state is unavailable")) {
        state = confirmSessionVolume(*m_system, m_id, compat::Session::Current, true);
        if (volumeProtected(*state, m_id) && (state->runtime.horm != false || !isCoveredByFileManagementExclusions(state->current, m_id, rel)))
          (void)requireIndividualCommitMode(*state);
      }
      return callUwfWrite(*m_system, compat::CommitFile{m_id, rel});
    });
  }
  WriteEffect commitFileDeletion(const std::string& path) const override {
    const auto rel = relativePath(path);
    return compat::synchronizedUwf(*m_system, [&] {
      auto state = stateForWrite(*m_system);
      if (requireObservedFact(state->current.filterEnabled, "The global Current filter state is unavailable")) {
        state = confirmSessionVolume(*m_system, m_id, compat::Session::Current, true);
        if (volumeProtected(*state, m_id)) (void)requireIndividualCommitMode(*state);
      }
      return callUwfWrite(*m_system, compat::CommitFileDeletion{m_id, rel});
    });
  }

 private:
  std::string relativePath(const std::string& path) const {
    if (!m_knownDriveLetter && !drive::split(path).letter.empty())
      throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global volume drive letter is unavailable");
    return toUwfFilePath(path, m_knownDriveLetter.value_or(std::string{}));
  }
  std::shared_ptr<compat::Uwf> m_system;
  std::string m_id;
  std::optional<std::string> m_knownDriveLetter;
  core::VolumeRecord m_volume;
};

class RegistryMaintenanceTarget final : public UwfRegistryMaintenanceTarget {
 public:
  explicit RegistryMaintenanceTarget(std::shared_ptr<compat::Uwf> system) : m_system(std::move(system)) {}
  std::vector<std::string> exclusions() const override {
    const auto state = m_system->stateSnapshot();
    return requireObservedFact(state->current.registryExclusions, "The global Current registry exclusions are unavailable");
  }
  std::uint32_t currentControlSet() const override {
    const auto state = m_system->stateSnapshot();
    return requireObservedFact(state->runtime.currentControlSet, "The global current registry control set is unavailable");
  }
  WriteEffect commit(const std::string& key, const std::string& valueName) const override {
    return compat::synchronizedUwf(*m_system, [&] {
      auto state = stateForWrite(*m_system);
      if (requireObservedFact(state->current.filterEnabled, "The global Current filter state is unavailable")) {
        const auto systemId = requireObservedFact(state->systemVolumeId, "The global system volume identity is unavailable");
        state = confirmSessionVolume(*m_system, systemId, compat::Session::Current, true);
        if (volumeProtected(*state, systemId)) {
          // RequestAdmissionRules leaves ordinary CommitRegistry open for provider-private
          // UWF-specific exclusions. Re-verify HORM, ROM, and FullCommit under the write
          // lock before dispatch (FullCommit returns success as a no-op without persisting
          // historical overlay values); under non-HORM ROM, keys confirmed in user
          // management exclusions still delegate to the provider's management no-op.
          if (state->runtime.horm != false || !isCoveredByRegistryManagementExclusions(state->current, key)) (void)requireIndividualCommitMode(*state);
        }
      }
      return callUwfWrite(*m_system, compat::CommitRegistry{key, valueName});
    });
  }
  WriteEffect commitDeletion(const std::string& key, const std::optional<std::string>& valueName) const override {
    return commitDeletionWithMode(key, valueName, true);
  }
  WriteEffect commitHistoricalDeletion(const std::string& key, const std::optional<std::string>& valueName) const override {
    return commitDeletionWithMode(key, valueName, false);
  }

 private:
  WriteEffect commitDeletionWithMode(const std::string& key, const std::optional<std::string>& valueName, const bool allowFullCommit) const {
    return compat::synchronizedUwf(*m_system, [&] {
      auto state = stateForWrite(*m_system);
      if (requireObservedFact(state->current.filterEnabled, "The global Current filter state is unavailable")) {
        const auto systemId = requireObservedFact(state->systemVolumeId, "The global system volume identity is unavailable");
        state = confirmSessionVolume(*m_system, systemId, compat::Session::Current, true);
        if (volumeProtected(*state, systemId)) (void)requireIndividualCommitMode(*state, allowFullCommit);
      }
      return callUwfWrite(*m_system, compat::CommitRegistryDeletion{key, valueName});
    });
  }
  std::shared_ptr<compat::Uwf> m_system;
};

class MaintenanceRepository final : public UwfMaintenanceRepository {
 public:
  explicit MaintenanceRepository(std::shared_ptr<compat::Uwf> system) : m_system(std::move(system)) {
    if (!m_system) throw std::invalid_argument("UWF compatibility service is required");
  }
  UwfCapability uwfCapability() const override { return resolveUwfCapability(*m_system); }
  CommitRequirement fileCommitRequirement(const std::string& volumeId) const override { return individualCommitRequirement(*m_system, &volumeId); }
  CommitRequirement registryCommitRequirement() const override { return individualCommitRequirement(*m_system); }
  CommitRequirement registryDeletionCommitRequirement() const override { return individualCommitRequirement(*m_system, nullptr, true); }
  AutomaticCommitDisposition automaticFileCommitDisposition(const std::string& volumeId) const override {
    auto state = confirmSessionVolume(*m_system, volumeId, compat::Session::Current, false);
    auto overlay = publishedOverlayPolicy(*state);
    if (overlay.preservesOverlayData()) {
      state = confirmSessionVolume(*m_system, volumeId, compat::Session::Next, false);
      overlay = publishedOverlayPolicy(*state);
    }
    const AutomaticCommitContext context{std::move(overlay), compat::individualCommitState(*state)};
    return uwf::app::automaticFileCommitDisposition(context, compat::volumeProtection(state->current, volumeId),
                                                    compat::volumeProtection(state->next, volumeId));
  }
  void refreshAutomaticCommitState(const std::stop_token stop = {}) const override {
    const auto response = m_system->refreshState({stop});
    if (response.failure) throwUwfOperationError(compat::Error(*response.failure, response.attempts));
  }
  CommitRequirement registryWriteRequirement() const override {
    auto state = stateForWrite(*m_system);
    if (state->current.filterEnabled != false && state->systemVolumeId) {
      const auto systemId = *state->systemVolumeId;
      state = confirmSessionVolume(*m_system, systemId, compat::Session::Current, true);
    }
    const auto modeState = compat::configurationModeState(*state);
    switch (core::registryWriteDisposition(modeState)) {
      case core::RegistryWriteDisposition::Direct:
        return CommitRequirement::alreadyPersistent();
      case core::RegistryWriteDisposition::RequiresCommit:
        return CommitRequirement::requiresUwfCommit(core::exclusionsBypassWrites(core::evaluateCommitRuntimeMode(modeState.runtime)));
      case core::RegistryWriteDisposition::HormActive:
        throw OperationError(std::make_error_code(std::errc::permission_denied), "Registry writes are unavailable while HORM is active.");
      case core::RegistryWriteDisposition::ReadOnlyMediaActive:
        throw OperationError(std::make_error_code(std::errc::permission_denied), "Registry writes cannot be persisted while Read-Only Media mode is active.");
      case core::RegistryWriteDisposition::Unknown:
        throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global registry write persistence state is unavailable");
    }
    throw std::logic_error("Unknown registry write disposition");
  }

  std::vector<std::shared_ptr<UwfVolumeTarget>> prepareVolumeTargets() const override {
    const auto state = m_system->stateSnapshot();
    if (!state->current.volumes)
      throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global Current volume inventory is unavailable");
    std::vector<std::shared_ptr<UwfVolumeTarget>> result;
    for (const auto& [id, observed] : *state->current.volumes.present()) {
      auto physicalDriveLetter = compat::resolvedPhysicalDriveLetter(*state, id, observed.driveLetter);
      result.push_back(std::make_shared<VolumeTarget>(m_system, id, observed, std::move(physicalDriveLetter)));
    }
    return result;
  }
  std::shared_ptr<UwfRegistryMaintenanceTarget> prepareRegistryMaintenance() const override { return std::make_shared<RegistryMaintenanceTarget>(m_system); }
  std::vector<std::string> nextRegistryExclusions() const override {
    const auto state = m_system->stateSnapshot();
    return requireObservedFact(state->next.registryExclusions, "The global Next registry exclusions are unavailable");
  }
  void addNextRegistryExclusion(const std::string& key) const override {
    (void)callUwfWrite(*m_system, compat::EditRegistryExclusion{key, compat::ExclusionAction::Add});
  }
  bool supportsNextExclusionDurability() const override {
    const auto state = m_system->stateSnapshot();
    return !state->current.overlayFlags.isUnsupported() && !state->next.overlayFlags.isUnsupported();
  }
  std::function<void()> preparePowerAction(const PowerAction action) const override {
    const compat::Power request{action == PowerAction::Shutdown ? compat::PowerAction::Shutdown : compat::PowerAction::Restart};
    const auto capability = m_system->probe(request);
    if (capability.support == compat::Support::Unsupported)
      throw OperationError(std::make_error_code(std::errc::operation_not_supported),
                           capability.reason.empty() ? "The requested UWF power action is unsupported." : capability.reason);
    if (capability.support == compat::Support::Unavailable)
      throw OperationError(std::make_error_code(std::errc::state_not_recoverable),
                           capability.reason.empty() ? "The requested UWF power action is unavailable." : capability.reason);
    const auto state = stateForWrite(*m_system);
    if (const auto rejected = compat::requestAdmissionFailure(request, *state)) throwUwfOperationError(compat::Error(rejected->failure()));
    return [system = m_system, request] { (void)callUwfWrite(*system, request); };
  }

 private:
  std::shared_ptr<compat::Uwf> m_system;
};
}  // namespace

std::shared_ptr<UwfMaintenanceRepository> uwfMaintenanceRepository(std::shared_ptr<compat::Uwf> system) {
  return std::make_shared<MaintenanceRepository>(std::move(system));
}
}  // namespace uwf::app
