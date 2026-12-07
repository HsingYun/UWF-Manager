// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/uwf/adapters/UwfOverlayMaintenance.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>

#include "application/uwf/adapters/UwfCall.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "domain/uwf/contracts/UwfStateFacts.h"
#include "domain/uwf/policies/CompatPolicies.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/concurrency/AtomicSnapshot.h"
#include "foundation/logging/Log.h"

namespace uwf::app {
namespace {
using namespace compat;

void throwIfCanceled(const std::stop_token stop) {
  if (stop.stop_requested()) throw MaintenanceValidationError(MaintenancePlanIssue::Canceled, std::errc::operation_canceled);
}
[[noreturn]] void reject(const MaintenanceValidationIssue issue, const std::errc code = std::errc::device_or_resource_busy) {
  throw MaintenanceValidationError(issue, code);
}
OverlayMaintenanceCapability capability(const Uwf& system, const Request& request) {
  try {
    const auto value = system.probe(request);
    const auto support = value.support == Support::Supported     ? OverlayMaintenanceSupport::Supported
                         : value.support == Support::Unsupported ? OverlayMaintenanceSupport::Unsupported
                         : value.support == Support::Unavailable ? OverlayMaintenanceSupport::Unavailable
                                                                 : OverlayMaintenanceSupport::Unknown;
    return {support, QString::fromStdString(value.reason)};
  } catch (const std::exception& error) {
    return {OverlayMaintenanceSupport::Unavailable, QString::fromUtf8(error.what())};
  }
}
QString observationError(const std::exception& error) {
  if (const auto* failure = dynamic_cast<const compat::Error*>(&error)) return QString::fromStdString(uwfDiagnostics(*failure));
  return QString::fromUtf8(error.what());
}

class UwfOverlayMaintenance final : public OverlayMaintenanceActions {
 public:
  UwfOverlayMaintenance(std::shared_ptr<Uwf> system, std::shared_ptr<const VolumeRepository> volumes, OverlayMaintenanceReadOnlyPorts observations)
      : m_system(std::move(system)), m_volumes(std::move(volumes)), m_observations(std::move(observations)) {
    if (!m_system) throw std::invalid_argument("UWF maintenance requires a compatibility service");
  }
  OverlayMaintenanceSnapshot observe(const std::stop_token stop) override {
    // Explicit reads refresh the shared publisher, including mount identity.
    // snapshot() remains a pure projection while this worker collects details.
    const std::lock_guard lock(m_observationMutex);
    throwIfCanceled(stop);
    const auto startedAt = std::chrono::steady_clock::now();
    const auto elapsedMs = [startedAt] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt).count(); };
    const auto physical = m_volumes ? std::optional{m_volumes->read(stop)} : std::nullopt;
    throwIfCanceled(stop);
    const auto refreshed = physical ? refreshUwfStateWithPhysicalInventory(*m_system, *physical, {stop}) : m_system->refreshState({stop});
    throwIfCanceled(stop);
    if (refreshed.failure || m_system->stateSnapshot()->refreshFailure) {
      m_hostDetails.store(nullptr);
      UWF_LOG_W("overlay-maintenance") << "observation failed: elapsedMs=" << elapsedMs();
      return *snapshot();
    }
    OverlayMaintenanceDetails result;
    const auto published = m_system->stateSnapshot();
    const auto readHostFact = [&](const auto& observation, QString& detail, auto assign) {
      if (!observation) {
        detail = QStringLiteral("No read-only host observation port was supplied.");
        return;
      }
      try {
        throwIfCanceled(stop);
        auto value = observation(stop);
        throwIfCanceled(stop);
        assign(std::move(value));
      } catch (const std::exception& error) {
        detail = observationError(error);
      }
    };
    readHostFact(m_observations.hibernationCapabilities, result.horm.hibernationError,
                 [&](const OverlayHibernationCapabilities capabilities) { result.horm.hibernationCapabilities = capabilities; });
    // Reuse the HORM blocker IDs captured during the single volume-inventory
    // IOCTL pass whenever available, avoiding a second full disk enumeration.
    if (published->current.filterEnabled != false) {
      if (published->runtime.hormUnprotectedVolumes) {
        result.horm.blockedVolumes = resolveBlockedHormVolumes(
            *published->runtime.hormUnprotectedVolumes, [&] { throwIfCanceled(stop); },
            [&](const std::string& path) { return m_volumes ? m_volumes->mountedPaths(path) : std::vector<std::string>{}; },
            result.horm.allVolumesProtectedError);
      } else {
        readHostFact(m_observations.hormVolumeProtection, result.horm.allVolumesProtectedError, [&](OverlayHormVolumeProtection value) {
          if (value.allProtected && !value.blockedVolumes.empty()) throw std::runtime_error("The HORM volume observation is inconsistent");
          for (auto& blocked : value.blockedVolumes) {
            const auto id = parseVolumeId(blocked.volumeId.toStdString());
            if (!id) throw std::runtime_error("A blocked-volume observation did not contain a complete volume GUID");
            blocked.volumeId = QString::fromStdString(*id);
          }
          result.horm.blockedVolumes = std::move(value.blockedVolumes);
          result.horm.allVolumesProtectedError = std::move(value.detailError);
        });
      }
    }
    if (physical) {
      auto& observedVolumes = result.storage.volumes.emplace();
      for (const auto& volume : *physical) {
        const auto id = parseVolumeId(volume.volumeName);
        if (!id) continue;
        const auto idText = QString::fromStdString(*id);
        const auto letter = QString::fromStdString(volume.driveLetter);
        const auto label = QString::fromStdString(volume.label);
        const bool eligible = core::supportsVolumeProtection(volume.support) && volume.physical.fixedMedia != false && volume.physical.supportedBus != false;
        const auto existing = std::ranges::find_if(observedVolumes, [&](const auto& entry) { return entry.id == idText; });
        if (existing != observedVolumes.end()) {
          if (existing->driveLetter.isEmpty() && !letter.isEmpty()) existing->driveLetter = letter;
          if (existing->label.isEmpty() && !label.isEmpty()) existing->label = label;
          if (!existing->freeBytes && volume.freeBytes) existing->freeBytes = volume.freeBytes;
          existing->eligible = existing->eligible && eligible;
          continue;
        }
        observedVolumes.push_back({idText, letter, label, volume.freeBytes, eligible, {}, {}});
      }
      try {
        throwIfCanceled(stop);
        result.storage.systemDrive = QString::fromStdString(m_volumes->systemDrive());
      } catch (const std::exception& error) {
        result.storage.systemDriveError = QString::fromUtf8(error.what());
      }
    }
    result.capabilities.fullCommit = capability(*m_system, SetBoolean{BooleanProperty::OverlayCommit, true});
    result.capabilities.horm = capability(*m_system, SetBoolean{BooleanProperty::HormEnabled, published->runtime.horm != true});
    const std::string target = (!result.storage.volumes || result.storage.volumes->empty()) ? "00000000-0000-0000-0000-000000000000"
                                                                                            : result.storage.volumes->front().id.toStdString();
    result.capabilities.swap = capability(*m_system, CreateSwapfile{target});
    result.capabilities.protectAll = capability(*m_system, ProtectAll{});
    result.capabilities.unprotectAll = capability(*m_system, UnprotectAll{});
    throwIfCanceled(stop);
    const auto volumeCount = result.storage.volumes ? result.storage.volumes->size() : 0;
    m_hostDetails.store(std::make_shared<const OverlayMaintenanceDetails>(std::move(result)));
    UWF_LOG_I("overlay-maintenance") << "observation completed: volumes=" << volumeCount << " elapsedMs=" << elapsedMs();
    return *snapshot();
  }
  std::optional<OverlayMaintenanceSnapshot> snapshot() const override { return projectState(); }

 private:
  std::optional<OverlayMaintenanceSnapshot> projectState() const {
    const auto host = m_hostDetails.load();
    OverlayMaintenanceSnapshot result{host ? *host : OverlayMaintenanceDetails{}, {}};
    const auto published = m_system->stateSnapshot();
    const auto& state = *published;
    result.policy = publishedOverlayPolicy(state);
    const auto mode = compat::configurationModeState(state);
    result.systemVolumeProtected = mode.systemVolumeProtected;
    result.runtime = mode.runtime;
    // Maintenance eligibility checks require a complete 32-bit disposition so
    // opaque driver bits are never masked into an idle 0 verdict.
    result.runtime.romDisposition = state.runtime.romDisposition.completeValue();
    result.storage.maximumOverlaySize = state.next.maximumOverlaySize;
    result.horm.allVolumesProtected = state.runtime.hormVolumesProtected;
    if (auto& capabilities = result.horm.hibernationCapabilities) {
      if (state.runtime.hiberFile) capabilities->hiberFilePresent = *state.runtime.hiberFile;
      result.horm.hibernationAvailable = capabilities->available();
    } else if (state.runtime.hiberFile == false) {
      result.horm.hibernationAvailable = false;
    }
    result.storage.systemVolumeId = state.systemVolumeId ? std::optional{QString::fromStdString(*state.systemVolumeId)} : std::nullopt;
    if (!m_volumes && state.next.volumes && !result.storage.volumes) result.storage.volumes.emplace();
    if (result.storage.volumes) {
      auto& volumes = *result.storage.volumes;
      const auto merge = [&](const SessionStateFacts& session, const bool next) {
        if (!session.volumes) return;
        for (const auto& [id, observed] : *session.volumes.present()) {
          auto found = std::ranges::find_if(volumes, [&](const auto& volume) { return parseVolumeId(volume.id.toStdString()) == parseVolumeId(id); });
          if (found == volumes.end()) {
            volumes.push_back({QString::fromStdString(id), {}, {}, std::nullopt, !m_volumes, {}, {}});
            found = std::prev(volumes.end());
          }
          if (const auto physicalLetter = resolvedPhysicalDriveLetter(state, id, observed.driveLetter))
            found->driveLetter = QString::fromStdString(*physicalLetter);
          else if (m_volumes)
            found->driveLetter.clear();
          else if (found->driveLetter.isEmpty() && observed.driveLetter)
            found->driveLetter = QString::fromStdString(*observed.driveLetter);
          (next ? found->nextMarker : found->currentMarker) = observed.swapfileMarker;
        }
      };
      merge(state.current, false);
      merge(state.next, true);
      for (auto& volume : volumes) {
        if (const auto id = parseVolumeId(volume.id.toStdString())) {
          if (const auto target = state.targets.find(*id); target != state.targets.end() && target->second.volumeEligibility)
            volume.eligible = target->second.volumeEligibility->protectionEligible;
          // Only default currentMarker to 0 when the volume is confirmed absent
          // from Current; preserve nullopt when a registered volume's marker read failed.
          if (volumePresence(state.current, *id) == false && !volume.currentMarker) volume.currentMarker = 0;
        }
      }
      std::ranges::sort(volumes, {}, &OverlaySwapVolume::id);
    }
    const auto storage = [&](const SessionStateFacts& session, const std::optional<std::int64_t> type) {
      OverlayStorageLocation location;
      const auto overlayType = core::overlayTypeFromValue(type);
      if (overlayType == core::OverlayType::RAM) {
        location.origin = OverlayStorageOrigin::NotUsed;
        return location;
      }
      if (overlayType != core::OverlayType::Disk) {
        location.issue = OverlayStorageIssue::OverlayTypeUnknown;
        return location;
      }
      if (!session.volumes.complete()) {
        location.issue = OverlayStorageIssue::ObservationUnavailable;
        location.diagnostics = QStringLiteral("The global configured-volume inventory is unavailable.");
        return location;
      }
      std::optional<std::string> selected;
      for (const auto& [id, observed] : *session.volumes.present()) {
        if (!observed.swapfileMarker) {
          location.issue = OverlayStorageIssue::MarkerUnavailable;
          location.diagnostics = QStringLiteral("The global storage marker is unavailable.");
          return location;
        }
        if (*observed.swapfileMarker == 0) continue;
        if (selected) {
          location.issue = OverlayStorageIssue::MultipleHosts;
          return location;
        }
        selected = id;
      }
      if (selected) {
        // Publish a location only after every registration has a readable
        // marker and the complete inventory identifies exactly one host.
        location.origin = OverlayStorageOrigin::ConfiguredMarker;
        location.volumeId = QString::fromStdString(*selected);
        if (result.storage.volumes) {
          const auto volume = std::ranges::find_if(*result.storage.volumes, [&](const auto& value) { return value.id == *location.volumeId; });
          if (volume != result.storage.volumes->end()) location.driveLetter = volume->driveLetter;
        } else if (const auto* observed = session.volumes.find(*selected)) {
          if (const auto physicalLetter = resolvedPhysicalDriveLetter(state, *selected, observed->driveLetter))
            location.driveLetter = QString::fromStdString(*physicalLetter);
          else if (!m_volumes && observed->driveLetter)
            location.driveLetter = QString::fromStdString(*observed->driveLetter);
        }
      } else {
        if (!result.storage.systemVolumeId && result.storage.systemDrive.isEmpty()) {
          location.issue = OverlayStorageIssue::SystemDriveUnavailable;
          return location;
        }
        location.origin = OverlayStorageOrigin::SystemDriveDefault;
        location.volumeId = result.storage.systemVolumeId;
        location.driveLetter = result.storage.systemDrive;
      }
      return location;
    };
    result.storage.current = storage(state.current, result.policy.current.overlayType.observedValue());
    result.storage.next = storage(state.next, result.policy.next.overlayType.observedValue());
    const auto projectScope = [&](const bool protect, OverlayBulkProtectionScope& target) {
      const auto projected = projectAllVolumeProtection(state, protect);
      target.satisfied = projected.value;
      target.targetVolumes.reset();
      if (const auto* confirmed = projected.confirmedVolumes()) {
        auto& volumes = target.targetVolumes.emplace();
        volumes.reserve(confirmed->size());
        for (const auto& volume : *confirmed) volumes.push_back(QString::fromStdString(volume.volume));
      }
    };
    projectScope(true, result.bulkProtection.protectAll);
    projectScope(false, result.bulkProtection.unprotectAll);
    if (state.refreshFailure) {
      const auto detail = QString::fromStdString(uwfDiagnostics(compat::Error(*state.refreshFailure)));
      if (!result.readError.contains(detail)) {
        if (!result.readError.isEmpty()) result.readError += QLatin1Char('\n');
        result.readError += detail;
      }
    } else if (!result.policy.current.filterEnabled.observedValue() && !result.runtime.hormEnabled && result.readError.isEmpty()) {
      result.readError = QStringLiteral("The global UWF maintenance state is unavailable.");
    }
    return result;
  }

 public:
  OverlayMaintenanceResult setAllVolumesProtected(const bool enabled, const std::stop_token stop) override {
    return perform(stop, [&](std::vector<AllVolumeProtectionItemResult>& items) {
      const Request request = enabled ? Request{ProtectAll{}} : Request{UnprotectAll{}};
      auto response = uwfWriteResponse(*m_system, request, {stop});
      if (const auto* batch = std::get_if<compat::AllVolumeProtectionResult>(&response.value)) {
        for (const auto& item : batch->items) {
          AllVolumeProtectionItemResult row;
          row.volumeId = QString::fromStdString(item.volume);
          row.confirmedProtection = item.confirmedProtection;
          row.effect = uwfWriteEffect(item.effect);
          if (item.failure) {
            row.error = QString::fromStdString(uwfDiagnostics(compat::Error(*item.failure, item.attempts)));
            row.failure = uwfOperationFailure(*item.failure);
          }
          items.push_back(std::move(row));
        }
      }
      if (response.failure) throwUwfOperationError(compat::Error(std::move(*response.failure), std::move(response.attempts)));
      return uwfWriteEffect(response.effect);
    });
  }

  OverlayMaintenanceResult fullCommit(const std::stop_token stop) override {
    return perform(stop, [&](auto&) { return callUwfWrite(*m_system, SetBoolean{BooleanProperty::OverlayCommit, true}, {stop}); });
  }

  OverlayMaintenanceResult createSwap(const QString& volume, const std::stop_token stop) override {
    const auto id = parseVolumeId(volume.toStdString());
    return perform(stop, [&](auto&) {
      if (!id) reject(MaintenancePlanIssue::StorageVolumeRequired, std::errc::invalid_argument);
      return callUwfWrite(*m_system, CreateSwapfile{*id}, {stop});
    });
  }

  OverlayMaintenanceResult setHorm(const bool enabled, const std::stop_token stop) override {
    return perform(stop, [&](auto&) { return callUwfWrite(*m_system, SetBoolean{BooleanProperty::HormEnabled, enabled}, {stop}); });
  }

 private:
  template <class Write>
  OverlayMaintenanceResult perform(const std::stop_token stop, Write write) {
    return compat::synchronizedUwf(*m_system, [&] { return performState(stop, write); });
  }
  template <class Write>
  OverlayMaintenanceResult performState(const std::stop_token stop, Write write) {
    std::vector<AllVolumeProtectionItemResult> items;
    std::optional<OverlayMaintenanceFailure> failure;
    WriteEffect effect = WriteEffect::None;
    try {
      throwIfCanceled(stop);
      effect = write(items);
    } catch (const MaintenanceValidationError& error) {
      const auto info = operationFailure(error);
      effect = info.effect;
      failure = OverlayMaintenanceFailure{info, error.issue(), {}};
    } catch (const std::exception& error) {
      const auto info = operationFailure(error);
      effect = info.effect;
      failure = OverlayMaintenanceFailure{info, std::nullopt, QString::fromUtf8(error.what())};
    } catch (...) {
      effect = WriteEffect::Uncertain;
      failure = OverlayMaintenanceFailure{OperationFailure{OperationFailureKind::Failed, WriteEffect::Uncertain, {}}, MaintenancePlanIssue::UnknownFailure, {}};
    }
    auto observed = *snapshot();
    if (failure) return OverlayMaintenanceResult::failed(std::move(observed), std::move(*failure), std::move(items));
    return OverlayMaintenanceResult::confirmed(std::move(observed), effect, std::move(items));
  }
  std::shared_ptr<Uwf> m_system;
  std::shared_ptr<const VolumeRepository> m_volumes;
  OverlayMaintenanceReadOnlyPorts m_observations;
  mutable std::mutex m_observationMutex;
  foundation::AtomicSnapshot<OverlayMaintenanceDetails> m_hostDetails;
};
}  // namespace
std::shared_ptr<OverlayMaintenanceActions> uwfOverlayMaintenance(std::shared_ptr<compat::Uwf> system, std::shared_ptr<const VolumeRepository> volumes,
                                                                 OverlayMaintenanceReadOnlyPorts observations) {
  return std::make_shared<UwfOverlayMaintenance>(std::move(system), std::move(volumes), std::move(observations));
}
}  // namespace uwf::app
