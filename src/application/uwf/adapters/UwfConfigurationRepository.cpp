// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/uwf/adapters/UwfConfigurationRepository.h"

#include <algorithm>
#include <exception>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/configuration/execution/ConfigurationResult.h"
#include "application/overlay/policy/OverlayPolicyConstraints.h"
#include "application/paths/PathPolicy.h"
#include "application/uwf/adapters/UwfCall.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "domain/uwf/contracts/UwfStateFacts.h"
#include "domain/uwf/policies/OverlayPolicy.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/logging/Log.h"
#include "foundation/paths/DriveLetter.h"

namespace uwf::app {

namespace {

using VolumeIdentities = std::map<std::string, std::string>;

std::string normalizedVolumeTargetKey(const std::string& target) {
  if (const auto id = compat::parseVolumeId(target)) return *id;
  if (const auto letter = drive::normalize(target); !letter.empty()) return letter;
  return target;
}

VolumeIdentities prepareVolumeIdentities(const core::PendingChanges& changes, const std::vector<core::VolumeRecord>& reviewedVolumes,
                                         const compat::Uwf& system) {
  VolumeIdentities identities;
  const auto state = system.stateSnapshot();
  // Retain the reviewed configuration GUID. Letter targets use the published
  // physical mount, matching native management lookup independently of Binding.
  const auto include = [&](const auto& edits) {
    for (const auto& [target, value] : edits) {
      (void)value;
      const auto key = normalizedVolumeTargetKey(target);
      if (const auto id = compat::parseVolumeId(target)) {
        identities.try_emplace(key, *id);
      } else if (const auto* configured = core::findVolumeConfiguration(reviewedVolumes, target)) {
        const auto configuredId = compat::parseVolumeId(configured->volumeName);
        if (!configuredId)
          throw OperationError(std::make_error_code(std::errc::invalid_argument), "The reviewed volume configuration has no valid identity", WriteEffect::None);
        identities.try_emplace(key, *configuredId);
      }
    }
  };
  include(changes.volumeProtect);
  include(changes.volumeBindings);
  include(changes.addFileExclusions);
  include(changes.removeFileExclusions);
  // Only published physical mounts establish a drive-to-volume mapping.
  for (const auto* session : {&state->current, &state->next}) {
    if (!session->volumes) continue;
    for (const auto& [id, _] : *session->volumes.present()) identities.try_emplace(normalizedVolumeTargetKey(id), id);
  }
  for (const auto& [id, target] : state->targets) {
    identities.try_emplace(normalizedVolumeTargetKey(id), id);
    if (!target.physicalDriveLetters) continue;
    for (const auto& letter : *target.physicalDriveLetters) {
      if (!letter.empty()) identities.try_emplace(normalizedVolumeTargetKey(letter), id);
    }
  }
  return identities;
}

std::uint32_t coreTypeToUwf(const core::OverlayType type) { return static_cast<std::uint32_t>(type); }

std::string overlayTypeLabel(const core::OverlayType type) {
  return type == core::OverlayType::RAM ? "RAM" : type == core::OverlayType::Disk ? "Disk" : "Unknown";
}

struct StepDescriptors {
  std::string success;
  std::string failure;
  ConfigurationStepMessage message{};
};

class ApplyJournal final {
 public:
  enum class StepResult { Confirmed, Failed };

  template <typename Action>
  StepResult apply(ConfigurationOperation operation, StepDescriptors descriptors, Action&& action, const bool prerequisiteConfirmed = true) {
    if (!prerequisiteConfirmed) {
      UWF_LOG_W("apply") << "dependent write skipped: context=" << descriptors.failure;
      recordStep(std::move(operation), descriptors.failure + ": Skipped because a prerequisite operation failed or could not be confirmed.",
                 ConfigurationStepOutcome::DependencySkipped, WriteEffect::None, false, std::move(descriptors.message));
      return StepResult::Failed;
    }
    try {
      const WriteEffect effect = action();
      // A completed ordinary configuration command still requires a fresh
      // snapshot, including a provider-confirmed unchanged result.
      recordStep(std::move(operation), std::move(descriptors.success), ConfigurationStepOutcome::Succeeded, effect, true, std::move(descriptors.message));
      return StepResult::Confirmed;
    } catch (const std::invalid_argument& error) {
      recordFailure(std::move(operation), descriptors.failure, std::move(descriptors.message), error, WriteEffect::None);
    } catch (const std::exception& error) {
      recordFailure(std::move(operation), descriptors.failure, std::move(descriptors.message), error, WriteEffect::Uncertain);
    } catch (...) {
      descriptors.message.unknownError = true;
      const std::string text = descriptors.failure + ": unknown error";
      UWF_LOG_E("apply") << "operation failed: error=" << text;
      recordStep(std::move(operation), text, ConfigurationStepOutcome::Failed, WriteEffect::Uncertain, false, std::move(descriptors.message));
    }
    return StepResult::Failed;
  }

  void recordFailure(std::optional<ConfigurationOperation> operation, const std::string& context, ConfigurationStepMessage message, const std::exception& error,
                     const WriteEffect fallback = WriteEffect::None) {
    const auto* opError = dynamic_cast<const OperationError*>(&error);
    const WriteEffect effect = opError ? opError->writeEffect() : fallback;
    const bool canceled = opError && opError->writeEffect() == WriteEffect::None && opError->failureKind() == OperationFailureKind::Canceled;
    message.errorDetail = error.what();
    const auto outcome = operation ? ConfigurationStepOutcome::Failed : ConfigurationStepOutcome::ExecutionFailed;
    recordStep(std::move(operation), context + ": " + error.what(), outcome, effect, false, std::move(message));
    LogStream log(canceled ? 'I' : 'E', "apply");
    log << (canceled ? "operation canceled: context=" : "operation failed: context=") << context << " confirmedWrite=" << m_result.anyWriteConfirmed()
        << " reconciliationRequired=" << m_result.reconciliationRequired() << " error=" << error.what();
  }

  [[nodiscard]] bool hasFailures() const { return m_result.failed(); }

  [[nodiscard]] ConfigurationApplyResult finish(const ConfigurationSettingsPhase& phase, std::optional<FileStagingWriteResult> staging) && {
    completeConfigurationResult(m_result, phase.operations());
    if (staging) {
      const auto operation = ConfigurationOperation{ConfigurationOperationKind::Staging, {}};
      const auto step = std::ranges::find_if(m_result.steps, [&](const auto& value) { return value.operation == operation; });
      if (step == m_result.steps.end()) throw std::logic_error("A staging receipt requires its planned operation");
      step->detail = std::move(*staging);
    }
    return std::move(m_result);
  }

  [[nodiscard]] bool satisfiesStagingCompletion(const ConfigurationSettingsPhase& phase) const {
    return phase.stagingCompletionAlternatives.empty() || std::ranges::any_of(phase.stagingCompletionAlternatives, [&](const auto& operation) {
             return std::ranges::any_of(m_result.steps,
                                        [&](const auto& step) { return step.operation == operation && step.outcome == ConfigurationStepOutcome::Succeeded; });
           });
  }

 private:
  void recordStep(std::optional<ConfigurationOperation> operation, std::string text, const ConfigurationStepOutcome outcome, const WriteEffect effect,
                  const bool requiresReconciliation, ConfigurationStepMessage message) {
    ConfigurationStepResult step{std::move(text), outcome, effect, std::move(operation), requiresReconciliation};
    step.message = std::move(message);
    recordConfigurationStep(m_result, std::move(step));
  }

  ConfigurationApplyResult m_result;
};

bool applyStagingStep(ApplyJournal& journal, const ConfigurationSettingsPhase& phase, const FileStagingWriteOperation& writeStaging,
                      std::optional<FileStagingWriteResult>& stagingResult) {
  if (!phase.staging || phase.staging->count() == 0) return true;
  const auto result = journal.apply(
      {ConfigurationOperationKind::Staging, {}},
      {.success = "File staging", .failure = "File staging could not be saved", .message = {.kind = ConfigurationStepTextKind::Staging}}, [&] {
        if (!writeStaging)
          throw OperationError(std::make_error_code(std::errc::invalid_argument), "file staging apply requires a prepared write", WriteEffect::None);
        stagingResult = writeStaging();
        if (stagingResult->failure) std::rethrow_exception(stagingResult->failure);
        return stagingResult->attempted ? WriteEffect::Confirmed : WriteEffect::None;
      });
  return result == ApplyJournal::StepResult::Confirmed;
}

void applyFilterStep(ApplyJournal& journal, const compat::Uwf& system, const bool enable, const bool prerequisiteConfirmed = true) {
  journal.apply(
      {ConfigurationOperationKind::Filter, {}},
      {.success = std::string("Filter: ") + (enable ? "Enabled" : "Disabled"),
       .failure = std::string("Failed to ") + (enable ? "enable" : "disable") + " filter",
       .message = {.kind = ConfigurationStepTextKind::Filter, .flagValue = enable}},
      [&] { return callUwfWrite(system, compat::SetBoolean{compat::BooleanProperty::FilterEnabled, enable}); }, prerequisiteConfirmed);
}

void executeOverlayWriteSteps(ApplyJournal& journal, const compat::Uwf& system, const core::OverlayConfigDelta& overlay,
                              const std::vector<core::OverlayWriteStep>& writes) {
  auto previous = ApplyJournal::StepResult::Confirmed;
  for (const auto& step : writes) {
    const bool ready = !step.requiresPrevious || previous == ApplyJournal::StepResult::Confirmed;
    switch (step.field) {
      case core::OverlayField::Type: {
        const auto type = *overlay.type;
        previous = journal.apply(
            {ConfigurationOperationKind::OverlayType, {}},
            {.success = "Overlay type set to " + overlayTypeLabel(type),
             .failure = "Failed to set overlay type",
             .message = {.kind = ConfigurationStepTextKind::OverlayType, .overlayType = type}},
            [&] { return callUwfWrite(system, compat::SetNumber{compat::NumberProperty::OverlayType, coreTypeToUwf(type)}); }, ready);
        break;
      }
      case core::OverlayField::MaximumSize: {
        const auto value = *overlay.maximumSizeMb;
        previous = journal.apply(
            {ConfigurationOperationKind::OverlaySize, {}},
            {.success = "Maximum overlay capacity set to " + std::to_string(value) + " MB",
             .failure = "Failed to set maximum capacity",
             .message = {.kind = ConfigurationStepTextKind::OverlaySize, .numericValue = value}},
            [&] { return callUwfWrite(system, compat::SetNumber{compat::NumberProperty::MaximumOverlaySize, value}); }, ready);
        break;
      }
      case core::OverlayField::WarningThreshold: {
        const auto value = *overlay.warningThresholdMb;
        previous = journal.apply(
            {ConfigurationOperationKind::WarningThreshold, {}},
            {.success = "Overlay warning threshold set to " + std::to_string(value) + " MB",
             .failure = "Failed to set warning threshold",
             .message = {.kind = ConfigurationStepTextKind::WarningThreshold, .numericValue = value}},
            [&] { return callUwfWrite(system, compat::SetNumber{compat::NumberProperty::WarningThreshold, value}); }, ready);
        break;
      }
      case core::OverlayField::CriticalThreshold: {
        const auto value = *overlay.criticalThresholdMb;
        previous = journal.apply(
            {ConfigurationOperationKind::CriticalThreshold, {}},
            {.success = "Overlay critical threshold set to " + std::to_string(value) + " MB",
             .failure = "Failed to set critical threshold",
             .message = {.kind = ConfigurationStepTextKind::CriticalThreshold, .numericValue = value}},
            [&] { return callUwfWrite(system, compat::SetNumber{compat::NumberProperty::CriticalThreshold, value}); }, ready);
        break;
      }
    }
  }
}

template <typename PlanWrites>
void applyOverlayPair(ApplyJournal& journal, const compat::Uwf& system, const core::OverlayConfigDelta& overlay, const char* readFailureContext,
                      const ConfigurationStepTextKind readFailureKind, PlanWrites&& planWrites) {
  try {
    const auto writes = planWrites();
    executeOverlayWriteSteps(journal, system, overlay, writes);
  } catch (const std::exception& error) {
    journal.recordFailure(std::nullopt, readFailureContext, {.kind = readFailureKind}, error);
  }
}

void applyOverlaySettings(ApplyJournal& journal, const compat::Uwf& system, const core::OverlayConfigDelta& overlay) {
  // Type/capacity pairs need a current baseline only to select their order.
  // Single setters retain their own admission (including accepting same-value
  // no-ops even when Current UWF is enabled).
  if (overlay.touchesTypeOrSize()) {
    applyOverlayPair(journal, system, overlay, "Failed to read overlay configuration", ConfigurationStepTextKind::OverlayConfigRead, [&] {
      if (!overlay.type || !overlay.maximumSizeMb)
        return std::vector{core::OverlayWriteStep{overlay.type ? core::OverlayField::Type : core::OverlayField::MaximumSize}};
      const auto published = system.stateSnapshot();
      if (!published->next.overlayType || !published->next.maximumOverlaySize)
        throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global Next overlay configuration is unavailable");
      const core::OverlayConfig baseline{.type = overlayTypeFromUwf(*published->next.overlayType), .maximumSizeMb = *published->next.maximumOverlaySize};
      return core::planOverlayWrites(baseline, {.type = overlay.type, .maximumSizeMb = overlay.maximumSizeMb});
    });
  }
  // Thresholds are global and writable while Current UWF is enabled.
  if (overlay.warningThresholdMb || overlay.criticalThresholdMb) {
    applyOverlayPair(journal, system, overlay, "Failed to read overlay state", ConfigurationStepTextKind::OverlayStateRead, [&] {
      if (!overlay.warningThresholdMb || !overlay.criticalThresholdMb)
        return std::vector{core::OverlayWriteStep{overlay.warningThresholdMb ? core::OverlayField::WarningThreshold : core::OverlayField::CriticalThreshold}};
      const auto published = system.stateSnapshot();
      if (!published->runtime.warningThreshold || !published->runtime.criticalThreshold)
        throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global overlay threshold state is unavailable");
      const core::OverlayConfig baseline{.warningThresholdMb = *published->runtime.warningThreshold,
                                         .criticalThresholdMb = *published->runtime.criticalThreshold};
      return core::planOverlayWrites(baseline, {.warningThresholdMb = overlay.warningThresholdMb, .criticalThresholdMb = overlay.criticalThresholdMb});
    });
  }
}

void applyVolumeChanges(ApplyJournal& journal, const compat::Uwf& system, const core::PendingChanges& pending,
                        const std::vector<core::VolumeRecord>& reviewedVolumes, const VolumeIdentities& identities) {
  if (pending.volumeProtect.empty() && pending.volumeBindings.empty() && pending.addFileExclusions.empty() && pending.removeFileExclusions.empty()) return;
  try {
    // Existing registrations admit independent edits. New registrations must
    // finish their protection prerequisite; a partially completed Add is insufficient.
    const auto publishedState = system.stateSnapshot();
    const auto& initial = publishedState->next;
    std::set<std::string> confirmedProtection;
    const auto volumeId = [&](const std::string& drive) -> const std::string& {
      const auto selected = identities.find(normalizedVolumeTargetKey(drive));
      if (selected == identities.end())
        throw OperationError(std::make_error_code(std::errc::no_such_device),
                             "The prepared configuration has no physical volume identity for the requested drive", WriteEffect::None);
      return selected->second;
    };
    const auto fileAddress = [&](const std::string& target) {
      if (const auto* configured = core::findVolumeConfiguration(reviewedVolumes, target)) return core::volumeMountDriveLetter(*configured);
      const auto letter = drive::normalize(target);
      if (!letter.empty()) return letter;
      const auto& id = volumeId(target);
      const auto* volume = compat::findVolumeFacts(initial, id);
      return drive::normalize(compat::resolvedPhysicalDriveLetter(*publishedState, id, volume ? volume->driveLetter : std::nullopt).value_or(std::string{}));
    };
    const auto filePattern = [&](const std::string& target, const std::string& path) {
      const auto address = paths::splitVolumeFilePath(QString::fromStdString(path));
      if (address && compat::parseVolumeId(address->volume)) {
        if (address->volume != volumeId(target))
          throw OperationError(std::make_error_code(std::errc::invalid_argument), "The file exclusion address belongs to a different volume",
                               WriteEffect::None);
        return address->relativePath.toStdString();
      }
      return toUwfFilePath(path, fileAddress(target));
    };
    const auto registrationReady = [&](const std::string& drive) {
      const auto& id = volumeId(drive);
      if (confirmedProtection.contains(id)) return true;
      if (const auto present = compat::volumePresence(initial, id)) return *present;
      throw OperationError(std::make_error_code(std::errc::state_not_recoverable), "The global Next volume membership is unavailable");
    };
    const auto displayVolume = [&](const std::string& target) -> std::string {
      if (const auto* configured = core::findVolumeConfiguration(reviewedVolumes, target)) {
        if (const auto letter = core::volumeMountDriveLetter(*configured); !letter.empty()) return letter;
        if (configured->physicalDriveLetter.has_value()) return target;
      }
      if (const auto letter = drive::normalize(target); !letter.empty()) return letter;
      if (const auto selected = identities.find(normalizedVolumeTargetKey(target)); selected != identities.end()) {
        const auto& id = selected->second;
        const auto* volume = compat::findVolumeFacts(initial, id);
        if (const auto resolved = compat::resolvedPhysicalDriveLetter(*publishedState, id, volume ? volume->driveLetter : std::nullopt)) {
          if (const auto letter = drive::normalize(*resolved); !letter.empty()) return letter;
        }
      }
      return target;
    };
    const auto displayFilePath = [&](const std::string& target, const std::string& path) -> std::string {
      const auto text = QString::fromStdString(path);
      if (const auto address = paths::splitVolumeFilePath(text)) {
        if (compat::parseVolumeId(address->volume)) {
          const auto volume = displayVolume(address->volume);
          if (const auto letter = drive::normalize(volume); !letter.empty()) return letter + address->relativePath.toStdString();
        }
        return path;
      }
      if (text.startsWith(u'\\') && !text.startsWith(QStringLiteral("\\\\"))) {
        const auto volume = displayVolume(target);
        if (const auto letter = drive::normalize(volume); !letter.empty()) return letter + path;
      }
      return path;
    };
    // A planned binding has its own receipt. Leave a new registration at
    // its native default until that step, even if its selector is a drive letter.
    std::set<std::string> bindingTargets;
    for (const auto& [target, binding] : pending.volumeBindings) {
      (void)binding;
      if (const auto it = identities.find(normalizedVolumeTargetKey(target)); it != identities.end()) bindingTargets.insert(it->second);
    }
    for (const auto& [drive, protect] : pending.volumeProtect) {
      const auto shownDrive = displayVolume(drive);
      const auto protectionResult = journal.apply(
          {ConfigurationOperationKind::VolumeProtection, drive},
          {.success = "Volume " + shownDrive + " protection: " + (protect ? "Enabled" : "Disabled"),
           .failure = std::string("Failed to ") + (protect ? "enable" : "disable") + " protection on volume " + shownDrive,
           .message = {.kind = ConfigurationStepTextKind::VolumeProtection, .target = shownDrive, .flagValue = protect}},
          [&] {
            const auto& id = volumeId(drive);
            const bool byIdentity = compat::parseVolumeId(drive).has_value();
            compat::SetVolume request{id, compat::VolumeProperty::Protected, protect, byIdentity ? std::string{} : drive::normalize(drive), !byIdentity};
            if (bindingTargets.contains(id)) request.bindByDriveLetterOnCreate.reset();
            return callUwfWrite(system, request);
          });
      if (protect && protectionResult == ApplyJournal::StepResult::Confirmed) confirmedProtection.insert(volumeId(drive));
    }
    for (const auto& [drive, binding] : pending.volumeBindings) {
      const auto shownDrive = displayVolume(drive);
      ConfigurationOperation operation{ConfigurationOperationKind::VolumeBinding, drive};
      StepDescriptors descriptors{.success = "Volume " + shownDrive + " bind by: " + (binding == core::VolumeBinding::VolumeId ? "volume ID" : "drive letter"),
                                  .failure = "Failed to set binding for volume " + shownDrive,
                                  .message = {.kind = ConfigurationStepTextKind::VolumeBinding, .target = shownDrive, .volumeBinding = binding}};
      bool ready = false;
      try {
        ready = registrationReady(drive);
      } catch (const std::exception& error) {
        journal.recordFailure(std::move(operation), descriptors.failure, std::move(descriptors.message), error);
        continue;
      }
      journal.apply(
          std::move(operation), std::move(descriptors),
          [&] {
            return callUwfWrite(system,
                                compat::SetVolume{volumeId(drive), compat::VolumeProperty::BindByDriveLetter, binding == core::VolumeBinding::DriveLetter});
          },
          ready);
    }
    for (const auto& [drive, paths] : pending.addFileExclusions) {
      const auto shownDrive = displayVolume(drive);
      for (const auto& path : paths) {
        const auto shownPath = displayFilePath(drive, path);
        ConfigurationOperation operation{ConfigurationOperationKind::AddFileExclusion, drive + path};
        StepDescriptors descriptors{.success = "Volume " + shownDrive + " added file exclusion: " + shownPath,
                                    .failure = "Volume " + shownDrive + " failed to add file exclusion " + shownPath,
                                    .message = {.kind = ConfigurationStepTextKind::AddFileExclusion, .target = shownDrive, .secondary = shownPath}};
        bool ready = false;
        try {
          ready = registrationReady(drive);
        } catch (const std::exception& error) {
          journal.recordFailure(std::move(operation), descriptors.failure, std::move(descriptors.message), error);
          continue;
        }
        journal.apply(
            std::move(operation), std::move(descriptors),
            [&] { return callUwfWrite(system, compat::EditFileExclusion{volumeId(drive), filePattern(drive, path), compat::ExclusionAction::Add}); }, ready);
      }
    }
    for (const auto& [drive, paths] : pending.removeFileExclusions) {
      const auto shownDrive = displayVolume(drive);
      for (const auto& path : paths) {
        const auto shownPath = displayFilePath(drive, path);
        journal.apply(
            {ConfigurationOperationKind::RemoveFileExclusion, drive + path},
            {.success = "Volume " + shownDrive + " removed file exclusion: " + shownPath,
             .failure = "Volume " + shownDrive + " failed to remove file exclusion " + shownPath,
             .message = {.kind = ConfigurationStepTextKind::RemoveFileExclusion, .target = shownDrive, .secondary = shownPath}},
            [&] { return callUwfWrite(system, compat::EditFileExclusion{volumeId(drive), filePattern(drive, path), compat::ExclusionAction::Remove}); });
      }
    }
  } catch (const std::exception& error) {
    journal.recordFailure(std::nullopt, "Failed to read volume configuration", {.kind = ConfigurationStepTextKind::VolumeConfigRead}, error);
  }
}

void applyRegistryChanges(ApplyJournal& journal, const compat::Uwf& system, const core::PendingChanges& pending) {
  if (pending.addRegistryExclusions.empty() && pending.removeRegistryExclusions.empty() && !pending.setPersistDomainSecretKey && !pending.setPersistTSCAL)
    return;
  for (const auto& k : pending.addRegistryExclusions) {
    journal.apply({ConfigurationOperationKind::AddRegistryExclusion, k},
                  {.success = "Added registry exclusion: " + k,
                   .failure = "Failed to add registry exclusion " + k,
                   .message = {.kind = ConfigurationStepTextKind::AddRegistryExclusion, .target = k}},
                  [&] { return callUwfWrite(system, compat::EditRegistryExclusion{k, compat::ExclusionAction::Add}); });
  }
  for (const auto& k : pending.removeRegistryExclusions) {
    journal.apply({ConfigurationOperationKind::RemoveRegistryExclusion, k},
                  {.success = "Removed registry exclusion: " + k,
                   .failure = "Failed to remove registry exclusion " + k,
                   .message = {.kind = ConfigurationStepTextKind::RemoveRegistryExclusion, .target = k}},
                  [&] { return callUwfWrite(system, compat::EditRegistryExclusion{k, compat::ExclusionAction::Remove}); });
  }
  if (pending.setPersistDomainSecretKey) {
    journal.apply(
        {ConfigurationOperationKind::DomainPersistence, {}},
        {.success = std::string("Domain Secret Key persistence: ") + (*pending.setPersistDomainSecretKey ? "Enabled" : "Disabled"),
         .failure = "Failed to update registry persistence switches",
         .message = {.kind = ConfigurationStepTextKind::DomainPersistence, .flagValue = *pending.setPersistDomainSecretKey}},
        [&] { return callUwfWrite(system, compat::SetBoolean{compat::BooleanProperty::PersistDomainSecretKey, *pending.setPersistDomainSecretKey}); });
  }
  if (pending.setPersistTSCAL) {
    journal.apply({ConfigurationOperationKind::LicensePersistence, {}},
                  {.success = std::string("TSCAL persistence: ") + (*pending.setPersistTSCAL ? "Enabled" : "Disabled"),
                   .failure = "Failed to update registry persistence switches",
                   .message = {.kind = ConfigurationStepTextKind::LicensePersistence, .flagValue = *pending.setPersistTSCAL}},
                  [&] { return callUwfWrite(system, compat::SetBoolean{compat::BooleanProperty::PersistTscal, *pending.setPersistTSCAL}); });
  }
}

ConfigurationApplyResult executeSettings(const compat::Uwf& system, const ConfigurationSettingsPhase& phase,
                                         const std::vector<core::VolumeRecord>& reviewedVolumes, const FileStagingWriteOperation& writeStaging,
                                         const VolumeIdentities& identities) {
  const auto& pending = phase.settings;
  std::optional<FileStagingWriteResult> stagingResult;
  ApplyJournal journal;

  if (!applyStagingStep(journal, phase, writeStaging, stagingResult)) return std::move(journal).finish(phase, std::move(stagingResult));

  // Disable filter upfront, but defer enabling until overlay, volume, and registry settings succeed.
  if (pending.setFilterEnabled && !*pending.setFilterEnabled) applyFilterStep(journal, system, false);
  applyOverlaySettings(journal, system, pending.setOverlay);
  applyVolumeChanges(journal, system, pending, reviewedVolumes, identities);
  applyRegistryChanges(journal, system, pending);
  if (pending.setFilterEnabled && *pending.setFilterEnabled) applyFilterStep(journal, system, true, !journal.hasFailures());

  // Storage completion and future-session coverage are separate facts. Only
  // the plan's actual durability dependencies can retain staging repair intent.
  if (stagingResult && !stagingResult->failure && !journal.satisfiesStagingCompletion(phase))
    stagingResult->failure = std::make_exception_ptr(
        OperationError(std::make_error_code(std::errc::state_not_recoverable), "File staging could not be saved", WriteEffect::Uncertain));

  return std::move(journal).finish(phase, std::move(stagingResult));
}

struct PlannedPolicyStep {
  ConfigurationOperationKind operation;
  OverlayProperty node;
  std::int64_t before = 0;
  std::int64_t requested = 0;
  std::optional<std::int64_t> observed{};
  ConfigurationStepOutcome outcome = ConfigurationStepOutcome::NotAttempted;
  WriteEffect effect = WriteEffect::None;
  std::optional<OverlayOption> option{};
};

OverlayPolicyFailure policyTransportFailure(const OverlayProperty node, std::string message, const WriteEffect effect = WriteEffect::None) {
  return {.origin = OverlayPolicyFailureOrigin::Transport,
          .kind = OperationFailureKind::Unavailable,
          .node = node,
          .operation = "ApplyOverlayPolicy",
          .message = std::move(message),
          .effect = effect};
}

WriteEffect dispatchPolicyWrite(compat::Uwf& system, const compat::Request& request, const OverlayProperty node) {
  try {
    auto response = system.execute(request);
    for (const auto& warning : response.warnings) UWF_LOG_W("uwf-overlay-policy") << warning;
    if (response.failure) throw compat::Error(std::move(*response.failure), std::move(response.attempts));
    return uwfWriteEffect(response.effect);
  } catch (const compat::Error& error) {
    const auto& failure = error.failure();
    throw OverlayPolicyError({.origin = overlayPolicyFailureOrigin(failure.kind),
                              .kind = uwfFailureKind(failure.kind),
                              .node = node,
                              .operation = "WriteOverlayProperty",
                              .message = failure.message,
                              .diagnostics = uwfDiagnostics(error),
                              .effect = uwfWriteEffect(failure.effect)});
  }
}

std::string_view effectName(const WriteEffect effect) {
  switch (effect) {
    case WriteEffect::None:
      return "none";
    case WriteEffect::Confirmed:
      return "confirmed";
    case WriteEffect::Uncertain:
      return "uncertain";
  }
  return "unknown";
}

std::string_view outcomeName(const ConfigurationStepOutcome outcome) {
  switch (outcome) {
    case ConfigurationStepOutcome::NotAttempted:
      return "not-attempted";
    case ConfigurationStepOutcome::Succeeded:
      return "succeeded";
    case ConfigurationStepOutcome::Failed:
      return "failed";
    default:
      return "other";
  }
}

std::string_view originName(const OverlayPolicyFailureOrigin origin) {
  switch (origin) {
    case OverlayPolicyFailureOrigin::Transport:
      return "transport";
    case OverlayPolicyFailureOrigin::Provider:
      return "provider";
    case OverlayPolicyFailureOrigin::Protocol:
      return "protocol";
    case OverlayPolicyFailureOrigin::Policy:
      return "policy";
    case OverlayPolicyFailureOrigin::Conflict:
      return "conflict";
  }
  return "unknown";
}

void logPolicyFailure(const OverlayPolicyFailure& info, const bool writeAttempted, const WriteEffect totalEffect, const std::vector<PlannedPolicyStep>& steps) {
  const bool blocked = !writeAttempted && totalEffect == WriteEffect::None &&
                       (info.origin == OverlayPolicyFailureOrigin::Policy || info.origin == OverlayPolicyFailureOrigin::Conflict);
  LogStream log(blocked ? 'W' : 'E', "uwf-overlay-policy");
  log << (blocked ? "apply blocked: " : "apply failed: ") << "origin=" << originName(info.origin) << " operation=" << info.operation
      << " node=" << overlayPropertyName(info.node) << " writeAttempted=" << writeAttempted << " effect=" << effectName(totalEffect)
      << " kind=" << static_cast<int>(info.kind) << " message=" << info.message << " diagnostics=" << info.diagnostics;
  for (const auto& step : steps) {
    log << " step[node=" << overlayPropertyName(step.node);
    if (step.option) log << " option=" << static_cast<int>(*step.option);
    log << " before=" << step.before << " requested=" << step.requested << " observed=";
    if (step.observed)
      log << *step.observed;
    else
      log << "unavailable";
    log << " outcome=" << outcomeName(step.outcome) << " effect=" << effectName(step.effect) << ']';
  }
}

ConfigurationStepResult buildPolicyStepReceipt(const PlannedPolicyStep& step, const OverlayPolicyDelta& changes,
                                               const std::optional<OverlayPolicyFailure>& failure) {
  const bool success = step.outcome == ConfigurationStepOutcome::Succeeded;
  const bool skipped = step.outcome == ConfigurationStepOutcome::NotAttempted;
  const auto flagTarget = step.option == OverlayOption::Passthrough     ? changes.passthrough
                          : step.option == OverlayOption::Persistent    ? changes.persistent
                          : step.option == OverlayOption::ReadOnlyMedia ? changes.readOnlyMedia
                                                                        : std::optional<bool>{};
  const std::string name = step.option == OverlayOption::Passthrough     ? std::string("Freespace Passthrough (") + (flagTarget == true ? "On)" : "Off)")
                           : step.option == OverlayOption::Persistent    ? std::string("Persistent Overlay (") + (flagTarget == true ? "On)" : "Off)")
                           : step.option == OverlayOption::ReadOnlyMedia ? std::string("Read-Only Media mode (") + (flagTarget == true ? "On)" : "Off)")
                           : changes.reset == PersistentReset::Preserve  ? std::string("Cancel clearing persistent data on next startup")
                                                                         : std::string("Clear persistent data on next startup");
  const std::string status = success ? "Succeeded" : skipped ? "Not applied" : "Failed";
  ConfigurationStepResult receipt{name + ": " + status, step.outcome, step.effect, ConfigurationOperation{step.operation, {}}};
  ConfigurationStepMessage msg;
  if (step.option) {
    msg.kind = ConfigurationStepTextKind::OverlayOption;
    msg.overlayOption = step.option;
    msg.flagValue = flagTarget;
  } else {
    msg.kind = ConfigurationStepTextKind::ResetPersistentState;
    msg.persistentReset = changes.reset;
  }
  if (step.outcome == ConfigurationStepOutcome::Failed && failure) {
    receipt.failure = *failure;
    receipt.description += ": " + failure->message;
    msg.errorDetail = failure->message;
  }
  receipt.message = std::move(msg);
  return receipt;
}

std::vector<PlannedPolicyStep> unstartedPolicySteps(const OverlayPolicyDelta& changes) {
  using K = ConfigurationOperationKind;
  std::vector<PlannedPolicyStep> steps;
  if (changes.passthrough)
    steps.push_back({.operation = K::OverlayPassthrough,
                     .node = OverlayProperty::NextOverlayFlags,
                     .requested = *changes.passthrough,
                     .option = OverlayOption::Passthrough});
  if (changes.persistent)
    steps.push_back(
        {.operation = K::OverlayPersistent, .node = OverlayProperty::NextOverlayFlags, .requested = *changes.persistent, .option = OverlayOption::Persistent});
  if (changes.readOnlyMedia)
    steps.push_back({.operation = K::OverlayReadOnlyMedia,
                     .node = OverlayProperty::NextOverlayFlags,
                     .requested = *changes.readOnlyMedia,
                     .option = OverlayOption::ReadOnlyMedia});
  if (changes.reset)
    steps.push_back(
        {.operation = K::ResetPersistentState, .node = OverlayProperty::ResetPersistentState, .requested = static_cast<std::int64_t>(*changes.reset)});
  return steps;
}

template <typename T, typename Extract>
void verifyReviewedBaseline(const OverlayProperty node, const PolicyObservation<T>& reviewed, const bool baselineSupplied, const std::int64_t observed,
                            Extract&& extract) {
  if (const auto* expected = reviewed.valuePtr()) {
    requireOverlayBaseline(node, observed, extract(*expected));
  } else if (const auto* failure = reviewed.failure()) {
    throw OverlayPolicyError(*failure);
  } else if (baselineSupplied) {
    throw OverlayPolicyError({.origin = OverlayPolicyFailureOrigin::Protocol,
                              .kind = OperationFailureKind::Unavailable,
                              .node = node,
                              .operation = "VerifyConfiguration",
                              .message = "Required overlay observation is unavailable"});
  }
}

ConfigurationApplyResult executeOverlayPolicy(compat::Uwf& system, const OverlayPolicyDelta& changes, const OverlayPolicySnapshot& baseline) {
  ConfigurationApplyResult result;
  system.synchronize([&] {
    auto snapshot = publishedOverlayPolicy(*system.stateSnapshot());
    std::vector<PlannedPolicyStep> steps;
    std::optional<OverlayPolicyFailure> failure;
    bool writeAttempted = false;

    try {
      validateOverlayPolicyUpdate(snapshot, changes).requireValid();
      using K = ConfigurationOperationKind;
      if (changes.flagMask() != 0) {
        const auto before = *snapshot.next.flags.valuePtr();
        verifyReviewedBaseline(OverlayProperty::NextOverlayFlags, baseline.next.flags, baseline.transportAvailable, before.raw,
                               [](const OverlayFlags flags) { return static_cast<std::int64_t>(flags.raw); });
        const auto planOption = [&](const K kind, const OverlayOption option, const std::optional<bool> requested, const bool original) {
          if (requested)
            steps.push_back({.operation = kind, .node = OverlayProperty::NextOverlayFlags, .before = original, .requested = *requested, .option = option});
        };
        planOption(K::OverlayPassthrough, OverlayOption::Passthrough, changes.passthrough, before.passthrough());
        planOption(K::OverlayPersistent, OverlayOption::Persistent, changes.persistent, before.persistent());
        planOption(K::OverlayReadOnlyMedia, OverlayOption::ReadOnlyMedia, changes.readOnlyMedia, before.readOnlyMedia());
      }
      if (changes.reset) {
        const auto before = *snapshot.resetPersistentState.valuePtr();
        verifyReviewedBaseline(OverlayProperty::ResetPersistentState, baseline.resetPersistentState, baseline.transportAvailable, before,
                               [](const std::int64_t value) { return value; });
        steps.push_back({.operation = K::ResetPersistentState,
                         .node = OverlayProperty::ResetPersistentState,
                         .before = before,
                         .requested = static_cast<std::int64_t>(*changes.reset)});
      }
    } catch (const OverlayPolicyError& error) {
      failure = error.failure();
    } catch (const std::exception& error) {
      failure = policyTransportFailure(OverlayProperty::NextOverlayFlags, error.what());
    } catch (...) {
      failure = policyTransportFailure(OverlayProperty::NextOverlayFlags, "Overlay policy planning failed with an unknown error");
    }

    if (failure) {
      logPolicyFailure(*failure, false, WriteEffect::None, {});
      for (const auto& step : unstartedPolicySteps(changes)) recordConfigurationStep(result, buildPolicyStepReceipt(step, changes, std::nullopt));
      ConfigurationStepResult batch{failure->operation + ": " + failure->message, ConfigurationStepOutcome::AdmissionFailed, WriteEffect::None};
      batch.failure = *failure;
      recordConfigurationStep(result, std::move(batch));
      result.observedOverlayPolicy = std::move(snapshot);
      return;
    }

    for (auto& step : steps) {
      try {
        writeAttempted = true;
        WriteEffect writeEffect = WriteEffect::None;
        if (step.option) {
          if (!core::overlayOptionMask(*step.option))
            throw OverlayPolicyError({.origin = OverlayPolicyFailureOrigin::Policy,
                                      .kind = OperationFailureKind::InvalidArgument,
                                      .node = OverlayProperty::NextOverlayFlags,
                                      .operation = "WriteOverlayProperty",
                                      .message = "The overlay property does not support this operation"});
          writeEffect = dispatchPolicyWrite(system, compat::SetOverlayOption{*step.option, step.requested != 0}, OverlayProperty::NextOverlayFlags);
        } else {
          if (step.requested < 0 || step.requested > std::numeric_limits<std::uint32_t>::max())
            throw OverlayPolicyError({.origin = OverlayPolicyFailureOrigin::Policy,
                                      .kind = OperationFailureKind::InvalidArgument,
                                      .node = step.node,
                                      .operation = "WriteOverlayProperty",
                                      .message = "The overlay property value is outside its unsigned 32-bit domain"});
          writeEffect = dispatchPolicyWrite(system, compat::SetNumber{compat::NumberProperty::ResetPersistentState, static_cast<std::uint32_t>(step.requested)},
                                            step.node);
        }
        if (writeEffect == WriteEffect::Uncertain)
          throw OverlayPolicyError({.origin = OverlayPolicyFailureOrigin::Protocol,
                                    .kind = OperationFailureKind::Failed,
                                    .node = step.node,
                                    .operation = "ApplyOverlayPolicy",
                                    .message = "The operations contract returned an uncertain success",
                                    .effect = WriteEffect::Uncertain});
        step.observed = step.requested;
        step.outcome = ConfigurationStepOutcome::Succeeded;
        step.effect = writeEffect;
        if (step.option) {
          const auto mask = core::overlayOptionMask(*step.option);
          if (auto* flags = snapshot.next.flags.valuePtr()) flags->raw = step.requested != 0 ? flags->raw | mask : flags->raw & ~mask;
        } else {
          snapshot.resetPersistentState = PolicyObservation<std::int64_t>::available(step.requested);
        }
        UWF_LOG_I("uwf-overlay-policy") << "command confirmed: node=" << overlayPropertyName(step.node) << " before=" << step.before
                                        << " requested=" << step.requested << " observed=" << *step.observed;
      } catch (const OverlayPolicyError& error) {
        failure = error.failure();
      } catch (const std::exception& error) {
        failure = policyTransportFailure(step.node, error.what(), WriteEffect::Uncertain);
      } catch (...) {
        failure = policyTransportFailure(step.node, "Overlay policy write failed with an unknown error", WriteEffect::Uncertain);
      }
      if (failure) {
        step.outcome = ConfigurationStepOutcome::Failed;
        step.effect = failure->effect;
        if (step.effect != WriteEffect::None) {
          if (step.option)
            snapshot.next.flags = PolicyObservation<OverlayFlags>::failed(*failure);
          else
            snapshot.resetPersistentState = PolicyObservation<std::int64_t>::failed(*failure);
        }
        break;
      }
    }

    for (const auto& step : steps) recordConfigurationStep(result, buildPolicyStepReceipt(step, changes, failure));
    if (failure) logPolicyFailure(*failure, writeAttempted, result.writeEffect(), steps);
    result.observedOverlayPolicy = std::move(snapshot);
  });
  return result;
}

class UwfConfigurationRepository final : public ConfigurationRepository {
 public:
  UwfConfigurationRepository(std::shared_ptr<compat::Uwf> system, std::shared_ptr<FileStagingPersistence> staging)
      : m_system(std::move(system)), m_staging(std::move(staging)) {
    if (!m_system) throw std::invalid_argument("UWF compatibility service is required");
  }

  OverlayPolicySnapshot publishedOverlayPolicy() const override { return uwf::app::publishedOverlayPolicy(*m_system->stateSnapshot()); }

  SettingsWrite prepareSettings(const ConfigurationSettingsPhase& phase, const std::vector<core::VolumeRecord>& reviewedVolumes) override {
    auto write = m_staging && phase.staging && phase.staging->count() != 0 ? m_staging->prepareWrite(*phase.staging) : FileStagingWriteOperation{};
    return [system = m_system, phase, reviewedVolumes, write = std::move(write)] {
      const bool touchesVolumes = !phase.settings.volumeProtect.empty() || !phase.settings.volumeBindings.empty() ||
                                  !phase.settings.addFileExclusions.empty() || !phase.settings.removeFileExclusions.empty();
      const auto identities = touchesVolumes ? prepareVolumeIdentities(phase.settings, reviewedVolumes, *system) : VolumeIdentities{};
      return executeSettings(*system, phase, reviewedVolumes, write, identities);
    };
  }

  ConfigurationApplyResult applyOverlayPolicy(const OverlayPolicyDelta& changes, const OverlayPolicySnapshot& baseline) override {
    return executeOverlayPolicy(*m_system, changes, baseline);
  }

  void completeWrite(const ConfigurationApplyResult& result) override {
    if (m_staging && result.staging()) m_staging->acceptWrite(*result.staging());
  }

 private:
  std::shared_ptr<compat::Uwf> m_system;
  std::shared_ptr<FileStagingPersistence> m_staging;
};

}  // namespace

std::shared_ptr<ConfigurationRepository> uwfConfigurationRepository(std::shared_ptr<compat::Uwf> system, std::shared_ptr<FileStagingPersistence> staging) {
  return std::make_shared<UwfConfigurationRepository>(std::move(system), std::move(staging));
}

}  // namespace uwf::app
