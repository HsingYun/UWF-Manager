// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/operations/contracts/OperationError.h"
#include "application/overlay/contracts/MaintenanceValidation.h"
#include "application/overlay/contracts/OverlayMaintenance.h"
#include "application/overlay/contracts/OverlayPolicy.h"
#include "application/staging/contracts/FileStagingTypes.h"

namespace uwf::app {

enum class ConfigurationStepOutcome {
  Succeeded,
  Failed,
  DependencySkipped,
  NotAttempted,
  PreparationFailed,
  AdmissionFailed,
  ExecutionFailed,
  VerificationFailed
};
struct ConfigurationMaintenanceDetail {
  OverlayMaintenanceSnapshot snapshot;
  std::vector<AllVolumeProtectionItemResult> allVolumeItems;
};
struct MaintenanceStepFailure {
  MaintenanceValidationIssue issue;
  std::optional<OperationFailure> operation{};
};
enum class ConfigurationStepTextKind {
  None,
  Staging,
  Filter,
  FilterRead,
  OverlayType,
  OverlaySize,
  OverlayConfigRead,
  WarningThreshold,
  CriticalThreshold,
  OverlayStateRead,
  VolumeProtection,
  VolumeBinding,
  AddFileExclusion,
  RemoveFileExclusion,
  VolumeConfigRead,
  AddRegistryExclusion,
  RemoveRegistryExclusion,
  DomainPersistence,
  LicensePersistence,
  RegistryFilterRead,
  OverlayOption,
  ResetPersistentState,
  Maintenance,
  UnknownError
};
// Language-neutral step metadata populated on worker threads; formatted on the UI thread.
struct ConfigurationStepMessage {
  ConfigurationStepTextKind kind = ConfigurationStepTextKind::None;
  std::string target{};
  std::string secondary{};
  std::optional<bool> flagValue{};
  std::optional<std::uint32_t> numericValue{};
  std::optional<core::OverlayType> overlayType{};
  std::optional<core::VolumeBinding> volumeBinding{};
  std::optional<OverlayOption> overlayOption{};
  std::optional<PersistentReset> persistentReset{};
  std::string errorDetail{};
  bool unknownError = false;
};
struct ConfigurationStepResult {
  using Failure = std::variant<std::monostate, MaintenanceStepFailure, OverlayPolicyFailure, OperationFailure>;
  using Detail = std::variant<std::monostate, ConfigurationMaintenanceDetail, FileStagingWriteResult>;

  std::string description;
  ConfigurationStepOutcome outcome;
  WriteEffect writeEffect = WriteEffect::None;
  std::optional<ConfigurationOperation> operation{};
  // A confirmed no-op may still invalidate the editor's observed baseline.
  bool requiresReconciliation = false;
  Failure failure{};
  Detail detail{};
  std::optional<ConfigurationStepMessage> message{};

  [[nodiscard]] const MaintenanceValidationIssue* validationIssue() const {
    const auto* value = std::get_if<MaintenanceStepFailure>(&failure);
    return value ? &value->issue : nullptr;
  }
  [[nodiscard]] const OverlayPolicyFailure* policyFailure() const { return std::get_if<OverlayPolicyFailure>(&failure); }
  [[nodiscard]] const OperationFailure* operationFailure() const {
    if (const auto* value = std::get_if<OperationFailure>(&failure)) return value;
    if (const auto* value = std::get_if<MaintenanceStepFailure>(&failure); value && value->operation) return &*value->operation;
    return nullptr;
  }
  [[nodiscard]] const ConfigurationMaintenanceDetail* maintenanceDetail() const { return std::get_if<ConfigurationMaintenanceDetail>(&detail); }
  [[nodiscard]] const FileStagingWriteResult* stagingResult() const { return std::get_if<FileStagingWriteResult>(&detail); }
};

struct ConfigurationApplyResult {
  // Operation receipts and batch failures are the sole execution facts. The
  // summaries below are projections; snapshots describe state, not receipts.
  std::vector<ConfigurationStepResult> steps{};
  std::optional<OverlayPolicySnapshot> observedOverlayPolicy{};
  std::optional<OverlayMaintenanceSnapshot> observedOverlayMaintenance{};

  [[nodiscard]] int succeededOperations() const { return count(ConfigurationStepOutcome::Succeeded); }
  [[nodiscard]] int failedOperations() const { return count(ConfigurationStepOutcome::Failed); }
  [[nodiscard]] int dependencySkippedOperations() const { return count(ConfigurationStepOutcome::DependencySkipped); }
  [[nodiscard]] int notAttemptedOperations() const { return count(ConfigurationStepOutcome::NotAttempted); }
  [[nodiscard]] int batchFailures() const {
    return count(ConfigurationStepOutcome::PreparationFailed) + count(ConfigurationStepOutcome::AdmissionFailed) +
           count(ConfigurationStepOutcome::ExecutionFailed) + count(ConfigurationStepOutcome::VerificationFailed);
  }
  [[nodiscard]] bool failed() const {
    return failedOperations() != 0 || dependencySkippedOperations() != 0 || notAttemptedOperations() != 0 || batchFailures() != 0;
  }
  [[nodiscard]] bool anyWriteConfirmed() const {
    return std::ranges::any_of(steps, [](const auto& step) {
      const auto* maintenance = step.maintenanceDetail();
      return step.writeEffect == WriteEffect::Confirmed ||
             (maintenance && std::ranges::any_of(maintenance->allVolumeItems, [](const auto& item) { return item.effect == WriteEffect::Confirmed; }));
    });
  }
  [[nodiscard]] WriteEffect writeEffect() const {
    auto effect = WriteEffect::None;
    for (const auto& step : steps) {
      effect = combineWriteEffects(effect, step.writeEffect);
      if (const auto* maintenance = step.maintenanceDetail())
        for (const auto& item : maintenance->allVolumeItems) effect = combineWriteEffects(effect, item.effect);
    }
    return effect;
  }
  [[nodiscard]] bool reconciliationRequired() const {
    return writeEffect() != WriteEffect::None || std::ranges::any_of(steps, [](const auto& step) { return step.requiresReconciliation; });
  }
  [[nodiscard]] const FileStagingWriteResult* staging() const {
    for (const auto& step : steps)
      if (const auto* result = step.stagingResult()) return result;
    return nullptr;
  }

 private:
  [[nodiscard]] int count(const ConfigurationStepOutcome outcome) const {
    return static_cast<int>(std::ranges::count(steps, outcome, &ConfigurationStepResult::outcome));
  }
};

class ConfigurationActions {
 public:
  using ApplyOperation = std::function<ConfigurationApplyResult()>;
  virtual ~ConfigurationActions() = default;
  [[nodiscard]] ConfigurationApplyResult apply(const ConfigurationPlan& plan) {
    const auto result = prepareApply(plan)();
    completeApply(result);
    return result;
  }
  // Prepare / publish run on the owner thread. The operation owns all worker
  // dependencies, independently of this facade and its QObject editors.
  [[nodiscard]] virtual ApplyOperation prepareApply(const ConfigurationPlan& plan) = 0;
  virtual void completeApply(const ConfigurationApplyResult&) {}
};

}  // namespace uwf::app
