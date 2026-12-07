// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/execution/ConfigurationPlanExecution.h"

#include <algorithm>
#include <exception>
#include <iomanip>
#include <type_traits>

#include "application/configuration/execution/ConfigurationResult.h"
#include "application/overlay/policy/OverlayPolicyConstraints.h"
#include "domain/uwf/contracts/Types.h"
#include "domain/uwf/policies/OverlayPolicy.h"
#include "foundation/logging/Log.h"

namespace uwf::app {
namespace {
template <typename T>
const T& require(const PolicyObservation<T>& field, OverlayProperty node) {
  if (const auto* value = field.valuePtr()) return *value;
  if (const auto* failure = field.failure()) throw OverlayPolicyError(*failure);
  throw OverlayPolicyError({.origin = OverlayPolicyFailureOrigin::Protocol,
                            .kind = OperationFailureKind::Protocol,
                            .node = node,
                            .operation = "VerifyConfiguration",
                            .message = "Required overlay observation is missing"});
}
void match(bool equal, OverlayProperty node) {
  if (!equal)
    throw OverlayPolicyError({.origin = OverlayPolicyFailureOrigin::Conflict,
                              .kind = OperationFailureKind::Conflict,
                              .node = node,
                              .operation = "VerifyConfiguration",
                              .message = "Configuration differs from the reviewed target"});
}
bool filterChangeVerifiesOverlayType(const ConfigurationPlan& plan, const OverlayPolicySnapshot& baseline) {
  return baseline.next.overlayType.isAvailable() && plan.changes.setFilterEnabled.has_value() && baseline.current.filterEnabled.observedValue() != true &&
         plan.overlayPolicy.passthrough == false;
}
void verifyPolicy(const ConfigurationPlan& plan, const OverlayPolicySnapshot& state) {
  const auto& delta = plan.overlayPolicy;
  const auto& baseline = plan.policySnapshot;
  const bool preservesPassthroughOff = preservesDiskPassthroughOffOnFilterChange(plan, baseline);
  validateOverlayPolicyPlan(plan, state).requireValid();
  if (preservesPassthroughOff) validateOverlayPolicyUpdate(state, {.passthrough = false}).requireValid();
  const bool verifiesOverlayType =
      plan.maintenance.storageVolume || plan.changes.setOverlay.type || preservesPassthroughOff || filterChangeVerifiesOverlayType(plan, baseline);
  if (verifiesOverlayType) {
    requireOverlayBaseline(OverlayProperty::NextOverlayType, require(state.next.overlayType, OverlayProperty::NextOverlayType),
                           require(baseline.next.overlayType, OverlayProperty::NextOverlayType));
  }
  const auto target = configurationOverlayTarget(plan, baseline);
  if (target.flagMask != 0) {
    const bool baselineExempt = target.allowUnsupportedFlags && baseline.next.flags.isUnsupported();
    const bool stateExempt = target.allowUnsupportedFlags && state.next.flags.isUnsupported();
    if (baselineExempt != stateExempt) {
      throw OverlayPolicyError({.origin = OverlayPolicyFailureOrigin::Conflict,
                                .kind = OperationFailureKind::Conflict,
                                .node = OverlayProperty::NextOverlayFlags,
                                .operation = "VerifyConfiguration",
                                .message = "UWF overlay flags availability changed since the reviewed baseline"});
    }
    if (!baselineExempt) {
      requireOverlayBaseline(OverlayProperty::NextOverlayFlags, require(state.next.flags, OverlayProperty::NextOverlayFlags).raw,
                             require(baseline.next.flags, OverlayProperty::NextOverlayFlags).raw);
    }
  }
  if (delta.reset) {
    requireOverlayBaseline(OverlayProperty::ResetPersistentState, require(state.resetPersistentState, OverlayProperty::ResetPersistentState),
                           require(baseline.resetPersistentState, OverlayProperty::ResetPersistentState));
  }
}
void verifyTarget(const ConfigurationPlan& plan, const OverlayPolicySnapshot& state) {
  const auto& baseline = plan.policySnapshot;
  const auto target = configurationOverlayTarget(plan, baseline);
  if (plan.maintenance.storageVolume || plan.changes.setOverlay.type || preservesDiskPassthroughOffOnFilterChange(plan, baseline) ||
      filterChangeVerifiesOverlayType(plan, baseline))
    match(require(state.next.overlayType, OverlayProperty::NextOverlayType) == static_cast<std::int64_t>(target.overlay.type),
          OverlayProperty::NextOverlayType);
  const bool flagsExempt = target.allowUnsupportedFlags && baseline.next.flags.isUnsupported() && state.next.flags.isUnsupported();
  if (target.flagMask != 0 && !flagsExempt) {
    const auto flags = require(state.next.flags, OverlayProperty::NextOverlayFlags);
    if (target.flags) match((flags.raw & target.flagMask) == (target.flags->raw & target.flagMask), OverlayProperty::NextOverlayFlags);
    if ((plan.maintenance.storageVolume || plan.changes.setOverlay.type) && target.overlay.type == core::OverlayType::Disk)
      match(!flags.readOnlyMedia(), OverlayProperty::NextOverlayFlags);
  }
  if (plan.overlayPolicy.reset)
    match(require(state.resetPersistentState, OverlayProperty::ResetPersistentState) == *target.reset, OverlayProperty::ResetPersistentState);
  if (clearRequiresNextPersistence(baseline, plan.overlayPolicy, target.flagMask)) {
    match(require(state.next.overlayType, OverlayProperty::NextOverlayType) == static_cast<std::int64_t>(core::OverlayType::Disk),
          OverlayProperty::NextOverlayType);
    match(require(state.next.flags, OverlayProperty::NextOverlayFlags).persistent(), OverlayProperty::NextOverlayFlags);
  }
}
void verifyStorageTarget(const ConfigurationPlan& plan, const OverlayMaintenanceSnapshot* state) {
  if (!plan.maintenance.storageVolume) return;
  const auto target = configurationOverlayTarget(plan);
  if (!state || state->storage.maximumOverlaySize != target.overlay.maximumSizeMb || !storageTargetSatisfied(*state, *plan.maintenance.storageVolume))
    throw OperationError(std::make_error_code(std::errc::state_not_recoverable),
                         "Published overlay storage differs from the reviewed target or is unavailable");
}
bool succeeded(const ConfigurationApplyResult& result, const ConfigurationOperationKind kind) {
  return std::ranges::any_of(
      result.steps, [kind](const auto& step) { return step.operation && step.operation->kind == kind && step.outcome == ConfigurationStepOutcome::Succeeded; });
}
void projectPhase(OverlayPolicySnapshot& state, const ConfigurationPhase& phase, const ConfigurationApplyResult& result) {
  if (result.observedOverlayPolicy) {
    state = *result.observedOverlayPolicy;
    return;
  }
  std::visit(
      [&](const auto& payload) {
        using R = std::decay_t<decltype(payload)>;
        if constexpr (std::is_same_v<R, ConfigurationSettingsPhase>) {
          if (payload.settings.setFilterEnabled && succeeded(result, ConfigurationOperationKind::Filter)) {
            const bool filterChanged = state.next.filterEnabled.observedValue() != *payload.settings.setFilterEnabled;
            state.next.filterEnabled = PolicyObservation<bool>::available(*payload.settings.setFilterEnabled);
            // Enabling or disabling UWF while Current UWF is off forces
            // OverlayFlags::Passthrough on for Disk overlays.
            if (filterChanged && state.current.filterEnabled.observedValue() != true &&
                core::overlayTypeFromValue(state.next.overlayType.observedValue()) == core::OverlayType::Disk) {
              if (auto* flags = state.next.flags.valuePtr()) flags->raw |= OverlayFlags::Passthrough;
            }
          }
          if (payload.settings.setOverlay.type && succeeded(result, ConfigurationOperationKind::OverlayType)) {
            const auto type = static_cast<std::int64_t>(*payload.settings.setOverlay.type);
            if (auto* flags = state.next.flags.valuePtr()) {
              const auto previous = core::overlayTypeFromValue(state.next.overlayType.observedValue());
              flags->raw = core::overlayFlagsAfterTypeChange(previous, *payload.settings.setOverlay.type, flags->raw);
            }
            state.next.overlayType = PolicyObservation<std::int64_t>::available(type);
          }
        } else if constexpr (std::is_same_v<R, ConfigurationOverlayPolicyPhase>) {
          const auto option = [&](const std::optional<bool> value, const ConfigurationOperationKind kind, const std::uint32_t mask) {
            if (value && succeeded(result, kind)) {
              if (auto* flags = state.next.flags.valuePtr()) flags->raw = *value ? flags->raw | mask : flags->raw & ~mask;
            }
          };
          option(payload.changes.passthrough, ConfigurationOperationKind::OverlayPassthrough, OverlayFlags::Passthrough);
          option(payload.changes.persistent, ConfigurationOperationKind::OverlayPersistent, OverlayFlags::Persistent);
          option(payload.changes.readOnlyMedia, ConfigurationOperationKind::OverlayReadOnlyMedia, OverlayFlags::ReadOnlyMedia);
          if (payload.changes.reset && succeeded(result, ConfigurationOperationKind::ResetPersistentState))
            state.resetPersistentState = PolicyObservation<std::int64_t>::available(static_cast<std::int64_t>(*payload.changes.reset));
        }
      },
      phase);
  if (result.observedOverlayMaintenance) {
    if (const auto* maintenance = std::get_if<ConfigurationMaintenancePhase>(&phase); maintenance && maintenance->changes.storageVolume) {
      state.next.overlayType = PolicyObservation<std::int64_t>::unobserved();
      state.next.flags = PolicyObservation<OverlayFlags>::unobserved();
    }
    auto observed = result.observedOverlayMaintenance->policy;
    observed.transportAvailable = state.transportAvailable;
    observed.fillUnobserved(state);
    state = std::move(observed);
  }
}
}  // namespace

void logConfigurationException(const std::string_view context, const std::exception_ptr failure, const ConfigurationApplyResult& result) noexcept {
  if (!failure) return;
  try {
    std::rethrow_exception(failure);
  } catch (const std::exception& error) {
    const auto* operation = dynamic_cast<const OperationError*>(&error);
    const auto* policy = dynamic_cast<const OverlayPolicyError*>(&error);
    const auto* validation = dynamic_cast<const MaintenanceValidationError*>(&error);
    const bool canceled = operation && operation->writeEffect() == WriteEffect::None && operation->failureKind() == OperationFailureKind::Canceled;
    const bool unchanged = !result.anyWriteConfirmed() && !result.reconciliationRequired();
    const bool blocked =
        unchanged &&
        (validation || (policy && policy->writeEffect() == WriteEffect::None &&
                        (policy->failure().origin == OverlayPolicyFailureOrigin::Policy || policy->failure().origin == OverlayPolicyFailureOrigin::Conflict)));
    LogStream log(canceled ? 'I' : blocked ? 'W' : 'E', "apply");
    log << (canceled  ? "configuration apply canceled: "
            : blocked ? "configuration apply blocked: "
                      : "configuration apply failed: ")
        << "context=" << context << " confirmedWrite=" << result.anyWriteConfirmed() << " reconciliationRequired=" << result.reconciliationRequired()
        << " succeeded=" << result.succeededOperations() << " failed=" << result.failedOperations()
        << " dependencySkipped=" << result.dependencySkippedOperations() << " notAttempted=" << result.notAttemptedOperations()
        << " batchFailures=" << result.batchFailures() << " error=" << error.what();
    if (const auto* system = dynamic_cast<const std::system_error*>(&error))
      log << " errorCode=0x" << std::hex << std::setfill('0') << std::setw(8) << static_cast<std::uint32_t>(system->code().value()) << std::dec;
    if (policy) {
      const auto& info = policy->failure();
      log << " origin=" << static_cast<int>(info.origin) << " operation=" << info.operation << " node=" << overlayPropertyName(info.node)
          << " kind=" << static_cast<int>(info.kind) << " message=" << info.message << " diagnostics=" << info.diagnostics;
    }
    if (validation) {
      log << " validationDomain=" << validation->issue().index();
      std::visit([&](const auto issue) { log << " validationIssue=" << static_cast<int>(issue); }, validation->issue());
    }
  } catch (...) {
    UWF_LOG_E("apply") << "configuration apply failed: context=" << context << " confirmedWrite=" << result.anyWriteConfirmed()
                       << " reconciliationRequired=" << result.reconciliationRequired() << " error=non-standard-exception";
  }
}

ConfigurationApplyResult executeConfigurationPlan(const ConfigurationPlan& plan, const std::vector<PreparedConfigurationPhase>& phases,
                                                  ConfigurationObservations published, const std::function<ConfigurationObservations(bool)>& readPublished) {
  ConfigurationApplyResult result;
  bool invoked = false;
  auto failureOutcome = ConfigurationStepOutcome::AdmissionFailed;
  const bool observe = plan.requiresPolicyContext();
  auto baseline = observe ? published.policy : plan.policySnapshot;
  try {
    if (observe) {
      result.observedOverlayPolicy = baseline;
      verifyPolicy(plan, baseline);
    }
    bool settingsChangedPolicyBaseline = false;
    for (const auto& prepared : phases) {
      if (settingsChangedPolicyBaseline && std::holds_alternative<ConfigurationOverlayPolicyPhase>(prepared.phase)) {
        // A completed settings command can change options or the live reset selector.
        // Keep its receipts before reading the publication used by the next writer.
        failureOutcome = ConfigurationStepOutcome::VerificationFailed;
        baseline = readPublished(false).policy;
        result.observedOverlayPolicy = baseline;
        settingsChangedPolicyBaseline = false;
      }
      // Each successful receipt advances the reviewed baseline for the next phase.
      invoked = true;
      failureOutcome = ConfigurationStepOutcome::ExecutionFailed;
      auto phaseResult = prepared.write(baseline);
      const bool failed = phaseResult.failed();
      if (phaseResult.observedOverlayPolicy)
        settingsChangedPolicyBaseline = false;
      else if (std::holds_alternative<ConfigurationSettingsPhase>(prepared.phase) && phaseResult.anyWriteConfirmed())
        settingsChangedPolicyBaseline = true;
      if (observe) projectPhase(baseline, prepared.phase, phaseResult);
      mergeConfigurationResult(result, std::move(phaseResult));
      if (observe) {
        result.observedOverlayPolicy = baseline;
      }
      if (failed) {
        UWF_LOG_I("apply") << "configuration result: succeeded=" << result.succeededOperations() << " failed=" << result.failedOperations()
                           << " dependencySkipped=" << result.dependencySkippedOperations() << " notAttempted=" << result.notAttemptedOperations()
                           << " batchFailures=" << result.batchFailures() << " confirmedWrite=" << result.anyWriteConfirmed()
                           << " reconciliationRequired=" << result.reconciliationRequired();
        break;
      }
    }
    const bool verifyFinal = !result.failed();
    const bool verifyCompletedStorage = result.failed() && plan.maintenance.storageVolume && succeeded(result, ConfigurationOperationKind::OverlayStorage);
    if (verifyFinal || verifyCompletedStorage) {
      failureOutcome = ConfigurationStepOutcome::VerificationFailed;
      auto finalState = readPublished(verifyCompletedStorage || !plan.maintenance.empty());
      if (observe) result.observedOverlayPolicy = finalState.policy;
      const bool maintenancePublished = finalState.maintenance.has_value();
      if (maintenancePublished) result.observedOverlayMaintenance = std::move(finalState).takeMaintenance();
      if (verifyFinal && observe) verifyTarget(plan, *result.observedOverlayPolicy);
      // A command receipt survives a missing final observation. Only the final
      // publication can independently verify the configured storage location.
      verifyStorageTarget(plan, maintenancePublished ? &*result.observedOverlayMaintenance : nullptr);
    }
  } catch (const std::exception& error) {
    auto effect = failureOutcome == ConfigurationStepOutcome::ExecutionFailed ? WriteEffect::Uncertain : WriteEffect::None;
    if (const auto* operation = dynamic_cast<const OperationError*>(&error)) effect = operation->writeEffect();
    ConfigurationStepResult failure{error.what(), failureOutcome, effect};
    if (const auto* validation = dynamic_cast<const MaintenanceValidationError*>(&error)) {
      failure.description.clear();
      failure.failure = MaintenanceStepFailure{validation->issue(), operationFailure(*validation)};
    } else if (const auto* configuration = dynamic_cast<const OverlayPolicyError*>(&error)) {
      failure.failure = configuration->failure();
    }
    recordConfigurationStep(result, std::move(failure));
    logConfigurationException("execute", std::current_exception(), result);
  } catch (...) {
    const auto effect = failureOutcome == ConfigurationStepOutcome::ExecutionFailed ? WriteEffect::Uncertain : WriteEffect::None;
    ConfigurationStepResult failure{"The operation failed with an unknown error.", failureOutcome, effect};
    failure.message = ConfigurationStepMessage{.kind = ConfigurationStepTextKind::UnknownError};
    recordConfigurationStep(result, std::move(failure));
    logConfigurationException("execute", std::current_exception(), result);
  }
  if (!invoked && !result.observedOverlayMaintenance) result.observedOverlayMaintenance = std::move(published).takeMaintenance();
  if (result.observedOverlayPolicy && result.observedOverlayMaintenance) result.observedOverlayMaintenance->policy = *result.observedOverlayPolicy;
  completeConfigurationResult(result, plan);
  return result;
}
}  // namespace uwf::app
