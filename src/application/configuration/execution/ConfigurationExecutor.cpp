// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/execution/ConfigurationExecutor.h"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "application/configuration/execution/ConfigurationPlanExecution.h"
#include "application/configuration/execution/ConfigurationResult.h"
#include "domain/uwf/contracts/Types.h"

namespace uwf::app {
namespace {
void validatePublishedMaintenance(const ConfigurationPlan& plan, const OverlayMaintenanceDetails& state, const OverlayPolicySnapshot& policy) {
  const auto& current = policy.current;
  validateOverlayMaintenancePlan(plan, {&state, current, policy.currentCommitState(state.runtimeState())});
  const auto missing = [](const MaintenancePlanIssue issue) { throw MaintenanceValidationError(issue, std::errc::state_not_recoverable); };
  if ((plan.maintenance.hormEnabled || plan.maintenance.allVolumesProtected) && !state.runtime.hormEnabled) missing(MaintenancePlanIssue::HormStateUnavailable);
  if (plan.maintenance.fullCommit &&
      (!current.filterEnabled.observedValue() || !current.flags.observedValue() || !state.runtime.hormEnabled || !state.runtime.fullCommit))
    missing(MaintenancePlanIssue::FullCommitStateUnavailable);
  if (plan.maintenance.storageVolume) {
    if (!current.filterEnabled.observedValue() || !state.runtime.hormEnabled) missing(MaintenancePlanIssue::StorageStateUnavailable);
    if (!state.storage.maximumOverlaySize && !plan.changes.setOverlay.maximumSizeMb) missing(MaintenancePlanIssue::StorageCapacityUnavailable);
    const auto reviewedCapacity = plan.reviewedOverlayCapacity();
    if (reviewedCapacity && state.storage.maximumOverlaySize && reviewedCapacity != state.storage.maximumOverlaySize)
      throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "Overlay capacity changed since the storage target was reviewed");
    if (!state.storage.volumes) missing(MaintenancePlanIssue::StorageInventoryUnavailable);
    const auto found = std::ranges::find_if(*state.storage.volumes,
                                            [&](const auto& volume) { return sameVolumeId(volume.id, *plan.maintenance.storageVolume) && volume.eligible; });
    if (found == state.storage.volumes->end()) missing(MaintenancePlanIssue::StorageVolumeUnavailable);
  }
}
std::string maintenanceOperationLabel(const ConfigurationOperationKind kind) {
  switch (kind) {
    case ConfigurationOperationKind::ProtectAllVolumes:
      return "Protect all";
    case ConfigurationOperationKind::UnprotectAllVolumes:
      return "Unprotect all";
    case ConfigurationOperationKind::OverlayStorage:
      return "Configure storage location";
    case ConfigurationOperationKind::Horm:
      return "Hibernate once / resume many (HORM)";
    case ConfigurationOperationKind::FullCommit:
      return "Full volume commit";
    default:
      return {};
  }
}
ConfigurationApplyResult executeMaintenance(const OverlayMaintenanceChanges& changes, OverlayMaintenanceActions& actions) {
  ConfigurationApplyResult result;
  for (const auto& operation : maintenanceOperations(changes)) {
    if (result.failed()) break;
    OverlayMaintenanceResult observed;
    const auto description = maintenanceOperationLabel(operation.kind);
    try {
      if (operation.kind == ConfigurationOperationKind::ProtectAllVolumes || operation.kind == ConfigurationOperationKind::UnprotectAllVolumes) {
        observed = actions.setAllVolumesProtected(*changes.allVolumesProtected);
      } else if (operation.kind == ConfigurationOperationKind::OverlayStorage) {
        observed = actions.createSwap(*changes.storageVolume);
      } else if (operation.kind == ConfigurationOperationKind::Horm) {
        observed = actions.setHorm(*changes.hormEnabled);
      } else {
        observed = actions.fullCommit();
      }
    } catch (const MaintenanceValidationError& error) {
      observed = OverlayMaintenanceResult::failed({}, {operationFailure(error), error.issue(), {}});
    } catch (const std::exception& error) {
      observed = OverlayMaintenanceResult::failed({}, {operationFailure(error), std::nullopt, QString::fromUtf8(error.what())});
    } catch (...) {
      observed = OverlayMaintenanceResult::failed(
          {}, {OperationFailure{OperationFailureKind::Failed, WriteEffect::Uncertain, {}}, MaintenancePlanIssue::UnknownFailure, {}});
    }
    const bool success = observed.succeeded();
    const bool hasValidationIssue = observed.failure && observed.failure->validationIssue.has_value();
    const std::string errorText = observed.failure ? observed.failure->detail.toStdString() : std::string{};
    const auto detail = success || hasValidationIssue || errorText.empty() ? description : description + ": " + errorText;
    ConfigurationStepResult receipt{detail, success ? ConfigurationStepOutcome::Succeeded : ConfigurationStepOutcome::Failed, observed.effect, operation};
    if (observed.failure) {
      if (observed.failure->validationIssue)
        receipt.failure = MaintenanceStepFailure{*observed.failure->validationIssue, observed.failure->operation};
      else
        receipt.failure = observed.failure->operation;
    }
    receipt.detail = ConfigurationMaintenanceDetail{observed.snapshot, std::move(observed.allVolumeItems)};
    receipt.message = ConfigurationStepMessage{.kind = ConfigurationStepTextKind::Maintenance, .errorDetail = errorText};
    recordConfigurationStep(result, std::move(receipt));
    result.observedOverlayMaintenance = std::move(observed.snapshot);
  }
  return result;
}
}  // namespace
ConfigurationExecutor::ConfigurationExecutor(std::shared_ptr<ConfigurationRepository> repository, std::shared_ptr<OverlayMaintenanceActions> maintenance)
    : m_repository(std::move(repository)), m_maintenance(std::move(maintenance)) {
  if (!m_repository) throw std::invalid_argument("Configuration repository must not be null");
}
ConfigurationActions::ApplyOperation ConfigurationExecutor::prepareApply(const ConfigurationPlan& plan) {
  if (!plan.maintenance.empty() && !m_maintenance)
    throw OperationError(std::make_error_code(std::errc::operation_not_supported), "This executor cannot apply maintenance operations");
  const auto prepareMaintenance = [&](OverlayMaintenanceChanges changes) {
    return [maintenance = m_maintenance, changes = std::move(changes)](const OverlayPolicySnapshot&) { return executeMaintenance(changes, *maintenance); };
  };
  std::vector<PreparedConfigurationPhase> prepared;
  for (auto& phase : configurationPhases(plan)) {
    auto write = std::visit(
        [&](const auto& payload) -> decltype(PreparedConfigurationPhase::write) {
          using Payload = std::decay_t<decltype(payload)>;
          if constexpr (std::is_same_v<Payload, ConfigurationSettingsPhase>) {
            return [settings = m_repository->prepareSettings(payload, plan.snapshot.next.volumes)](const OverlayPolicySnapshot&) { return settings(); };
          } else if constexpr (std::is_same_v<Payload, ConfigurationOverlayPolicyPhase>) {
            return [repository = m_repository, changes = payload.changes](const OverlayPolicySnapshot& baseline) {
              return repository->applyOverlayPolicy(changes, baseline);
            };
          } else if constexpr (std::is_same_v<Payload, ConfigurationBulkProtectionPhase>)
            return prepareMaintenance({.allVolumesProtected = payload.enabled});
          else {
            static_assert(std::is_same_v<Payload, ConfigurationMaintenancePhase>);
            return prepareMaintenance(payload.changes);
          }
        },
        phase);
    prepared.push_back({std::move(phase), std::move(write)});
  }
  return [plan, prepared = std::move(prepared), repository = m_repository, maintenance = m_maintenance] {
    const bool needsPolicy = plan.requiresPolicyContext();
    const bool needsMaintenance = !plan.maintenance.empty();
    const auto readPublished = [&](const bool includeMaintenance) {
      ConfigurationObservations observed;
      if (needsPolicy) observed.policy = repository->publishedOverlayPolicy();
      if (maintenance && (includeMaintenance || (needsPolicy && plan.maintenanceSnapshot))) {
        if (auto state = maintenance->snapshot()) {
          if (needsPolicy)
            observed.policy.fillUnobserved(state->policy);
          else
            observed.policy = std::move(state->policy);
          if (includeMaintenance) observed.maintenance = std::move(*state);
        }
      }
      return observed;
    };
    ConfigurationApplyResult admission;
    ConfigurationObservations published;
    try {
      published = readPublished(needsMaintenance);
      if (!plan.maintenance.empty()) {
        const OverlayMaintenanceDetails missing;
        validatePublishedMaintenance(plan, published.maintenance ? *published.maintenance : missing, published.policy);
      }
    } catch (const std::exception& error) {
      admission.observedOverlayMaintenance = std::move(published).takeMaintenance();
      ConfigurationStepResult failure{{}, ConfigurationStepOutcome::AdmissionFailed, WriteEffect::None};
      if (const auto* validation = dynamic_cast<const MaintenanceValidationError*>(&error))
        failure.failure = MaintenanceStepFailure{validation->issue(), operationFailure(*validation)};
      else
        failure.description = error.what();
      recordConfigurationStep(admission, std::move(failure));
      completeConfigurationResult(admission, plan);
      logConfigurationException("admission", std::current_exception(), admission);
      return admission;
    }
    return executeConfigurationPlan(plan, prepared, std::move(published), readPublished);
  };
}
void ConfigurationExecutor::completeApply(const ConfigurationApplyResult& result) { m_repository->completeWrite(result); }
}  // namespace uwf::app
