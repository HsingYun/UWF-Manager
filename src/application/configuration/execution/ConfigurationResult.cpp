// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/execution/ConfigurationResult.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "application/localization/ApplicationText.h"
#include "application/localization/OverlayTypeText.h"
#include "application/paths/ExclusionCoverage.h"

namespace uwf::app {
namespace {
QString localizeStepErrorDetail(const std::string& detail) {
  if (detail == kStagingListChangedError)
    return ApplicationText::tr("The saved file staging list changed after this plan was opened. Refresh and review the changes.");
  if (detail == kStagingListMismatchError) return ApplicationText::tr("The saved file staging list does not match the accepted plan.");
  if (detail == kStagingExclusionConflictError)
    return ApplicationText::tr(
        "UWF exclusion settings prevent a reliable commit of the file staging list. Remove the conflicting exclusion and restart before applying this change.");
  return localizeExclusionCommitReason(QString::fromStdString(detail));
}

QString appendStepError(const QString& prefix, const ConfigurationStepResult& step, const ConfigurationStepMessage& msg) {
  if (step.outcome == ConfigurationStepOutcome::DependencySkipped)
    return prefix + QStringLiteral(": ") + ApplicationText::tr("Skipped because a prerequisite operation failed or could not be confirmed.");
  if (msg.unknownError) return prefix + ApplicationText::tr(": unknown error");
  if (!msg.errorDetail.empty()) return prefix + QStringLiteral(": ") + localizeStepErrorDetail(msg.errorDetail);
  return prefix;
}
}  // namespace

void recordConfigurationStep(ConfigurationApplyResult& result, ConfigurationStepResult step) { result.steps.push_back(std::move(step)); }

void mergeConfigurationResult(ConfigurationApplyResult& result, ConfigurationApplyResult phase) {
  const auto append = [](auto& target, auto& source) {
    target.insert(target.end(), std::make_move_iterator(source.begin()), std::make_move_iterator(source.end()));
  };
  append(result.steps, phase.steps);
  if (phase.observedOverlayPolicy) result.observedOverlayPolicy = std::move(phase.observedOverlayPolicy);
  if (phase.observedOverlayMaintenance) result.observedOverlayMaintenance = std::move(phase.observedOverlayMaintenance);
}

void completeConfigurationResult(ConfigurationApplyResult& result, const std::vector<ConfigurationOperation>& operations) {
  for (const auto& operation : operations)
    if (std::ranges::none_of(result.steps, [&](const auto& step) { return step.operation == operation; }))
      result.steps.push_back({{}, ConfigurationStepOutcome::NotAttempted, WriteEffect::None, operation});
}

QString formatConfigurationStep(const ConfigurationStepResult& step) {
  if (!step.message) return QString::fromStdString(step.description);
  const auto& msg = *step.message;
  const bool ok = step.outcome == ConfigurationStepOutcome::Succeeded;
  const auto target = QString::fromStdString(msg.target);
  const auto secondary = QString::fromStdString(msg.secondary);
  using K = ConfigurationStepTextKind;
  switch (msg.kind) {
    case K::None:
      return QString::fromStdString(step.description);
    case K::Staging:
      return ok ? ApplicationText::tr("File staging") : appendStepError(ApplicationText::tr("File staging could not be saved"), step, msg);
    case K::Filter: {
      const bool enable = msg.flagValue.value_or(false);
      return ok ? ApplicationText::tr("✓ Filter: %1").arg(enable ? ApplicationText::tr("Enabled") : ApplicationText::tr("Disabled"))
                : appendStepError(ApplicationText::tr("✘ Failed to %1 filter").arg(enable ? ApplicationText::tr("enable") : ApplicationText::tr("disable")),
                                  step, msg);
    }
    case K::FilterRead:
      return appendStepError(ApplicationText::tr("✘ Failed to read filter state"), step, msg);
    case K::OverlayType:
      return ok ? ApplicationText::tr("✓ Overlay type set to %1").arg(app::overlayTypeText(msg.overlayType.value_or(core::OverlayType::Unknown)))
                : appendStepError(ApplicationText::tr("✘ Failed to set overlay type"), step, msg);
    case K::OverlaySize:
      return ok ? ApplicationText::tr("✓ Maximum overlay capacity set to %1 MB").arg(msg.numericValue.value_or(0))
                : appendStepError(ApplicationText::tr("✘ Failed to set maximum capacity"), step, msg);
    case K::OverlayConfigRead:
      return appendStepError(ApplicationText::tr("✘ Failed to read overlay configuration"), step, msg);
    case K::WarningThreshold:
      return ok ? ApplicationText::tr("✓ Overlay warning threshold set to %1 MB").arg(msg.numericValue.value_or(0))
                : appendStepError(ApplicationText::tr("✘ Failed to set warning threshold"), step, msg);
    case K::CriticalThreshold:
      return ok ? ApplicationText::tr("✓ Overlay critical threshold set to %1 MB").arg(msg.numericValue.value_or(0))
                : appendStepError(ApplicationText::tr("✘ Failed to set critical threshold"), step, msg);
    case K::OverlayStateRead:
      return appendStepError(ApplicationText::tr("✘ Failed to read overlay state"), step, msg);
    case K::VolumeProtection: {
      const bool protect = msg.flagValue.value_or(false);
      return ok ? ApplicationText::tr("✓ Volume %1 protection: %2").arg(target, protect ? ApplicationText::tr("Enabled") : ApplicationText::tr("Disabled"))
                : appendStepError(ApplicationText::tr("✘ Failed to %1 protection on volume %2")
                                      .arg(protect ? ApplicationText::tr("enable") : ApplicationText::tr("disable"), target),
                                  step, msg);
    }
    case K::VolumeBinding:
      return ok ? ApplicationText::tr("✓ Volume %1 bind by: %2")
                      .arg(target, msg.volumeBinding == core::VolumeBinding::VolumeId ? ApplicationText::tr("volume ID") : ApplicationText::tr("drive letter"))
                : appendStepError(ApplicationText::tr("✘ Failed to set binding for volume %1").arg(target), step, msg);
    case K::AddFileExclusion:
      return ok ? ApplicationText::tr("✓ Volume %1 added file exclusion: %2").arg(target, secondary)
                : appendStepError(ApplicationText::tr("✘ Volume %1 failed to add file exclusion %2").arg(target, secondary), step, msg);
    case K::RemoveFileExclusion:
      return ok ? ApplicationText::tr("✓ Volume %1 removed file exclusion: %2").arg(target, secondary)
                : appendStepError(ApplicationText::tr("✘ Volume %1 failed to remove file exclusion %2").arg(target, secondary), step, msg);
    case K::VolumeConfigRead:
      return appendStepError(ApplicationText::tr("✘ Failed to read volume configuration"), step, msg);
    case K::AddRegistryExclusion:
      return ok ? ApplicationText::tr("✓ Added registry exclusion: %1").arg(target)
                : appendStepError(ApplicationText::tr("✘ Failed to add registry exclusion %1").arg(target), step, msg);
    case K::RemoveRegistryExclusion:
      return ok ? ApplicationText::tr("✓ Removed registry exclusion: %1").arg(target)
                : appendStepError(ApplicationText::tr("✘ Failed to remove registry exclusion %1").arg(target), step, msg);
    case K::DomainPersistence:
      return ok ? ApplicationText::tr("✓ %1 persistence: %2")
                      .arg(ApplicationText::tr("Domain Secret Key (DomainSecretKey)"),
                           msg.flagValue.value_or(false) ? ApplicationText::tr("Enabled") : ApplicationText::tr("Disabled"))
                : appendStepError(ApplicationText::tr("✘ Failed to update registry persistence switches"), step, msg);
    case K::LicensePersistence:
      return ok ? ApplicationText::tr("✓ %1 persistence: %2")
                      .arg(ApplicationText::tr("Terminal Services Client Access License (TSCAL)"),
                           msg.flagValue.value_or(false) ? ApplicationText::tr("Enabled") : ApplicationText::tr("Disabled"))
                : appendStepError(ApplicationText::tr("✘ Failed to update registry persistence switches"), step, msg);
    case K::RegistryFilterRead:
      return appendStepError(ApplicationText::tr("✘ Failed to read registry filter"), step, msg);
    case K::OverlayOption:
    case K::ResetPersistentState: {
      const auto enabledLabel = [](const std::optional<bool> requested) {
        return requested ? (*requested ? ApplicationText::tr("On") : ApplicationText::tr("Off")) : QString{};
      };
      const auto withState = [](const QString& label, const QString& state) { return state.isEmpty() ? label : QStringLiteral("%1 (%2)").arg(label, state); };
      const auto name = msg.overlayOption == OverlayOption::Passthrough  ? withState(ApplicationText::tr("Freespace Passthrough"), enabledLabel(msg.flagValue))
                        : msg.overlayOption == OverlayOption::Persistent ? withState(ApplicationText::tr("Persistent Overlay"), enabledLabel(msg.flagValue))
                        : msg.overlayOption == OverlayOption::ReadOnlyMedia
                            ? withState(ApplicationText::tr("Read-Only Media mode"), enabledLabel(msg.flagValue))
                        : msg.persistentReset == PersistentReset::Preserve ? ApplicationText::tr("Cancel clearing persistent data on next startup")
                                                                           : ApplicationText::tr("Clear persistent data on next startup");
      const bool skipped = step.outcome == ConfigurationStepOutcome::NotAttempted;
      const auto status = ok ? ApplicationText::tr("Succeeded") : skipped ? ApplicationText::tr("Not applied") : ApplicationText::tr("Failed");
      QString line = name + QStringLiteral(": ") + status;
      if (!msg.errorDetail.empty()) line += QStringLiteral(": ") + QString::fromStdString(msg.errorDetail);
      return line;
    }
    case K::Maintenance: {
      QString title;
      if (step.operation) {
        switch (step.operation->kind) {
          case ConfigurationOperationKind::ProtectAllVolumes:
            title = ApplicationText::tr("Protect all");
            break;
          case ConfigurationOperationKind::UnprotectAllVolumes:
            title = ApplicationText::tr("Unprotect all");
            break;
          case ConfigurationOperationKind::OverlayStorage:
            title = ApplicationText::tr("Configure storage location");
            break;
          case ConfigurationOperationKind::Horm:
            title = ApplicationText::tr("Hibernate once / resume many") + QStringLiteral(" (HORM)");
            break;
          case ConfigurationOperationKind::FullCommit:
            title = ApplicationText::tr("Full volume commit");
            break;
          default:
            break;
        }
      }
      if (title.isEmpty()) return QString::fromStdString(step.description);
      return ok || step.validationIssue() || msg.errorDetail.empty() ? title : title + QStringLiteral(": ") + QString::fromStdString(msg.errorDetail);
    }
    case K::UnknownError:
      return ApplicationText::tr("The operation failed with an unknown error.");
  }
  return QString::fromStdString(step.description);
}

}  // namespace uwf::app
