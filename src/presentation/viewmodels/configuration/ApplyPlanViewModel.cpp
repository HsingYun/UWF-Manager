// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/configuration/ApplyPlanViewModel.h"

#include <QPointer>
#include <QStringList>
#include <algorithm>
#include <stdexcept>
#include <utility>

#include "application/configuration/commands/UwfmgrCommandCodec.h"
#include "application/configuration/execution/ConfigurationPlanExecution.h"
#include "application/configuration/execution/ConfigurationResult.h"
#include "application/localization/OverlayTypeText.h"
#include "application/operations/contracts/OperationError.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/paths/DriveLetter.h"
#include "presentation/viewmodels/common/PresentationText.h"
#include "presentation/viewmodels/common/TextFileExport.h"
#include "presentation/viewmodels/configuration/MaintenanceValidationText.h"
#include "presentation/viewmodels/configuration/OverlayAdvancedViewModel.h"
#include "presentation/viewmodels/configuration/OverlayMaintenanceViewModel.h"

namespace uwf::presentation {
namespace {
QString commandPreview(const app::ConfigurationScript& script) {
  QStringList lines;
  for (const auto& command : script.commands) lines.append(QString::fromStdString(app::renderUwfmgrCommand(command)));
  const auto scope = app::configurationScriptScope(script);
  if (!scope.empty()) {
    if (!lines.isEmpty()) lines.append(QString{});
    lines.append(QString::fromStdString(scope));
  }
  return lines.join(u'\n');
}
QString activationTimingText(const app::ConfigurationActivationTiming timing) {
  switch (timing) {
    case app::ConfigurationActivationTiming::OnApply:
      return PresentationText::tr("Takes effect when applied");
    case app::ConfigurationActivationTiming::WhenUwfStarts:
      return PresentationText::tr("Used when UWF starts");
    case app::ConfigurationActivationTiming::AfterRestart:
      return PresentationText::tr("Takes effect after restart");
    case app::ConfigurationActivationTiming::Mixed:
      return PresentationText::tr("Mixed activation times");
  }
  return {};
}
QString persistentResetText(const std::optional<app::PersistentReset> mode) {
  if (mode) {
    switch (*mode) {
      case app::PersistentReset::Preserve:
        return PresentationText::tr("Not scheduled to clear");
      case app::PersistentReset::Clear:
        return PresentationText::tr("Scheduled to clear");
      case app::PersistentReset::UseSavedMode:
        return PresentationText::tr("Use saved mode");
    }
  }
  return PresentationText::tr("Unknown");
}
QString describeConfigurationOperation(const app::ConfigurationPlan& plan, const app::ConfigurationOperation& operation) {
  using K = app::ConfigurationOperationKind;
  using F = OverlayAdvancedViewModel::Field;
  const auto withTarget = [](const QString& label, const QString& target) { return target.isEmpty() ? label : QStringLiteral("%1 (%2)").arg(label, target); };
  const auto rawTarget = QString::fromStdString(operation.target);
  const auto volumeTarget = [&] {
    const auto letter = plan.volumeDriveLetter(operation.target);
    return QString::fromStdString(letter.empty() ? operation.target : letter);
  };
  const auto fileTarget = [&](const auto& groups) {
    for (const auto& [drive, paths] : groups) {
      for (const auto& path : paths) {
        if (drive + path == operation.target) return QString::fromStdString(plan.displayFileExclusionPath(drive, path));
      }
    }
    return QString::fromStdString(plan.displayFileExclusionPath({}, operation.target));
  };
  switch (operation.kind) {
    case K::Staging:
      return PresentationText::tr("File staging");
    case K::Filter:
      return PresentationText::tr("Write protection");
    case K::OverlayType:
      return PresentationText::tr("Overlay type");
    case K::OverlaySize:
      return PresentationText::tr("Maximum overlay capacity");
    case K::WarningThreshold:
      return PresentationText::tr("Warning threshold");
    case K::CriticalThreshold:
      return PresentationText::tr("Critical threshold");
    case K::VolumeProtection:
      return withTarget(PresentationText::tr("Volume protection"), volumeTarget());
    case K::VolumeBinding:
      return withTarget(PresentationText::tr("Volume identity"), volumeTarget());
    case K::AddFileExclusion:
      return withTarget(PresentationText::tr("File exclusions"), fileTarget(plan.changes.addFileExclusions));
    case K::RemoveFileExclusion:
      return withTarget(PresentationText::tr("File exclusions"), fileTarget(plan.changes.removeFileExclusions));
    case K::AddRegistryExclusion:
    case K::RemoveRegistryExclusion:
      return withTarget(PresentationText::tr("Registry exclusions"), rawTarget);
    case K::DomainPersistence:
      return PresentationText::tr("Domain Secret Key persistence");
    case K::LicensePersistence:
      return PresentationText::tr("Terminal Services license persistence");
    case K::OverlayPassthrough:
      return OverlayAdvancedViewModel::fieldName(F::Passthrough);
    case K::OverlayPersistent:
      return OverlayAdvancedViewModel::fieldName(F::Persistent);
    case K::OverlayReadOnlyMedia:
      return OverlayAdvancedViewModel::fieldName(F::ReadOnlyMedia);
    case K::ResetPersistentState:
      return OverlayAdvancedViewModel::fieldName(F::Reset);
    case K::ProtectAllVolumes:
      return PresentationText::tr("Protect all");
    case K::UnprotectAllVolumes:
      return PresentationText::tr("Unprotect all");
    case K::OverlayStorage:
      return withTarget(PresentationText::tr("Configure storage location"), volumeTarget());
    case K::Horm:
      return PresentationText::tr("Hibernate once / resume many");
    case K::FullCommit:
      return PresentationText::tr("Full volume commit");
  }
  return {};
}
void appendUniqueWarning(QString& warning, const QString& text) {
  if (text.isEmpty() || warning.contains(text)) return;
  if (!warning.isEmpty()) warning += u'\n';
  warning += text;
}
QString enabledText(const bool value) { return value ? PresentationText::tr("On") : PresentationText::tr("Off"); }
QString sizeText(const uint32_t value) { return QStringLiteral("%L1 MB").arg(value); }

void appendProtectionGroup(const app::ConfigurationPlan& plan, const bool validPlan, const app::OverlayConfigurationTarget& overlayTarget,
                           QList<ApplyPlanViewModel::ChangeGroup>& groups, QString& warning) {
  ApplyPlanViewModel::ChangeGroup protection{PresentationText::tr("Protection and overlay"), QStringLiteral(":/icons/enhanced.svg"), {}};
  const auto& baseline = plan.snapshot.next;
  const auto overlayBefore = plan.overlayBaseline();
  const auto overlayTypeBefore = overlayBefore.type;
  if (plan.changes.setFilterEnabled) {
    const bool liftsCurrentRom = !*plan.changes.setFilterEnabled && plan.snapshot.uwfAvailable && plan.snapshot.current.filter.enabled &&
                                 core::effectiveReadOnlyMedia(plan.policySnapshot.configurationModeState(plan.snapshot).runtime) == true;
    protection.items.append({PresentationText::tr("Write protection"),
                             liftsCurrentRom ? PresentationText::tr("Disables UWF at next startup and immediately lifts current Read-Only Media restrictions.")
                                             : PresentationText::tr("UWF filter"),
                             enabledText(baseline.filter.enabled), enabledText(*plan.changes.setFilterEnabled)});
    if (liftsCurrentRom && validPlan)
      appendUniqueWarning(warning,
                          PresentationText::tr("Disabling UWF immediately lifts Read-Only Media commit restrictions for the rest of this startup and blocks "
                                               "Full Volume Commit and HORM until restart."));
  }
  const auto& overlay = plan.changes.setOverlay;
  if (overlay.type || (plan.maintenance.storageVolume && overlayTypeBefore != overlayTarget.overlay.type))
    protection.items.append({PresentationText::tr("Overlay type"), PresentationText::tr("Storage"), app::overlayTypeText(overlayTypeBefore),
                             app::overlayTypeText(overlayTarget.overlay.type)});
  if (overlay.maximumSizeMb)
    protection.items.append({PresentationText::tr("Maximum overlay capacity"), app::overlayTypeText(overlayTarget.overlay.type),
                             sizeText(overlayBefore.maximumSizeMb), sizeText(*overlay.maximumSizeMb)});
  if (overlay.warningThresholdMb)
    protection.items.append({PresentationText::tr("Warning threshold"),
                             activationTimingText(plan.activationTiming(app::ConfigurationOperationKind::WarningThreshold)),
                             sizeText(overlayBefore.warningThresholdMb), sizeText(*overlay.warningThresholdMb)});
  if (overlay.criticalThresholdMb)
    protection.items.append({PresentationText::tr("Critical threshold"),
                             activationTimingText(plan.activationTiming(app::ConfigurationOperationKind::CriticalThreshold)),
                             sizeText(overlayBefore.criticalThresholdMb), sizeText(*overlay.criticalThresholdMb)});
  if (validPlan && overlayTarget.overlay.maximumSizeMb > 0 && (overlay.maximumSizeMb || overlay.warningThresholdMb || overlay.criticalThresholdMb)) {
    const auto maxMb = overlayTarget.overlay.maximumSizeMb;
    const auto warnMb = overlayTarget.overlay.warningThresholdMb;
    const auto critMb = overlayTarget.overlay.criticalThresholdMb;
    if ((warnMb > 0 && warnMb >= maxMb) || (critMb > 0 && critMb >= maxMb))
      appendUniqueWarning(
          warning,
          PresentationText::tr("A configured warning or critical threshold is at or above the maximum overlay capacity and may never trigger before the "
                               "overlay fills."));
  }
  if (plan.maintenance.allVolumesProtected) {
    const bool enabled = *plan.maintenance.allVolumesProtected;
    const auto& observed = plan.maintenanceSnapshot;
    const auto confirmed =
        observed ? (enabled ? observed->bulkProtection.protectAll.satisfied : observed->bulkProtection.unprotectAll.satisfied) : std::nullopt;
    protection.items.append({enabled ? PresentationText::tr("Protect all") : PresentationText::tr("Unprotect all"),
                             PresentationText::tr("Will take effect at the next startup after applying."),
                             confirmed ? (*confirmed ? PresentationText::tr("Met") : PresentationText::tr("Not met")) : PresentationText::tr("Unknown"),
                             PresentationText::tr("Met")});
  }
  for (const auto& [drive, protect] : plan.changes.volumeProtect) {
    const auto identity = QString::fromStdString(core::volumeIdentity(drive));
    const auto* found = core::findVolumeConfiguration(baseline, drive);
    const auto letter = plan.volumeDriveLetter(drive);
    const bool hasLetter = !letter.empty();
    const auto target = QString::fromStdString(letter);
    const auto bulk = plan.maintenance.allVolumesProtected;
    const auto before = bulk && protect != *bulk ? enabledText(*bulk) : !found ? PresentationText::tr("Unknown") : enabledText(found->isProtected);
    protection.items.append({hasLetter ? PresentationText::tr("Volume %1 protection").arg(target) : PresentationText::tr("Volume protection"),
                             hasLetter ? PresentationText::tr("Write protection") : identity, before, enabledText(protect)});
  }
  for (const auto& [drive, targetBinding] : plan.changes.volumeBindings) {
    const auto binding = [](const core::VolumeBinding value) {
      return value == core::VolumeBinding::VolumeId ? PresentationText::tr("By volume ID") : PresentationText::tr("By drive letter");
    };
    const auto* found = core::findVolumeConfiguration(baseline, drive);
    const auto before = found                                          ? binding(found->binding)
                        : plan.maintenance.allVolumesProtected == true ? binding(core::VolumeBinding::VolumeId)
                                                                       : PresentationText::tr("Unknown");
    const auto address = plan.volumeDriveLetter(drive);
    protection.items.append({PresentationText::tr("Volume %1 binding").arg(QString::fromStdString(address.empty() ? drive : address)),
                             PresentationText::tr("Volume identity"), before, binding(targetBinding)});
  }
  if (!protection.items.isEmpty()) groups.append(std::move(protection));
}

void appendAdvancedGroup(const app::ConfigurationPlan& plan, const bool validPlan, const app::OverlayConfigurationTarget& overlayTarget,
                         QList<ApplyPlanViewModel::ChangeGroup>& groups, QString& warning) {
  const auto& overlayBaseline = plan.policySnapshot;
  ApplyPlanViewModel::ChangeGroup advanced{PresentationText::tr("Overlay advanced settings"), QStringLiteral(":/icons/settings.svg"), {}};
  const auto flagsBefore = overlayBaseline.next.flags.observedValue();
  const auto addFlag = [&](OverlayAdvancedViewModel::Field field, const std::optional<bool> requested, const auto readFlag) {
    const auto before = flagsBefore ? std::optional{readFlag(*flagsBefore)} : std::nullopt;
    const auto after = overlayTarget.flags ? std::optional{readFlag(*overlayTarget.flags)} : requested;
    if (!requested && (!before || !after || before == after)) return;
    const bool retainedExplicit = requested.has_value() && before && after && before == after;
    advanced.items.append({OverlayAdvancedViewModel::fieldName(field),
                           retainedExplicit
                               ? PresentationText::tr("Retained explicitly (overrides Disk overlay default). Takes effect at the next startup after applying.")
                               : PresentationText::tr("Will take effect at the next startup after applying."),
                           before ? enabledText(*before) : PresentationText::tr("Unknown"), after ? enabledText(*after) : PresentationText::tr("Unknown")});
  };
  addFlag(OverlayAdvancedViewModel::Field::Passthrough, plan.overlayPolicy.passthrough, [](const app::OverlayFlags flags) { return flags.passthrough(); });
  addFlag(OverlayAdvancedViewModel::Field::Persistent, plan.overlayPolicy.persistent, [](const app::OverlayFlags flags) { return flags.persistent(); });
  addFlag(OverlayAdvancedViewModel::Field::ReadOnlyMedia, plan.overlayPolicy.readOnlyMedia,
          [](const app::OverlayFlags flags) { return flags.readOnlyMedia(); });
  if (!advanced.items.isEmpty()) groups.append(std::move(advanced));
  if (plan.overlayPolicy.reset) {
    const bool clear = plan.overlayPolicy.reset == app::PersistentReset::Clear;
    const bool nextFilterEnabled = plan.changes.setFilterEnabled.value_or(plan.snapshot.next.filter.enabled);
    const auto description =
        clear ? PresentationText::tr("Clears once at the next startup, then preserves data. The current session is not cleared immediately.")
        : nextFilterEnabled
            ? PresentationText::tr("Cancels the scheduled clear at the next startup, preserving persistent overlay data.")
            : PresentationText::tr(
                  "Cancels the scheduled clear request. Because UWF is disabled for the next startup, the persistent overlay will not be loaded.");
    groups.append({PresentationText::tr("Reset persistent overlay · One-time request"),
                   QStringLiteral(":/icons/restart.svg"),
                   {{OverlayAdvancedViewModel::fieldName(OverlayAdvancedViewModel::Field::Reset), description, persistentResetText(overlayBaseline.resetMode()),
                     persistentResetText(plan.overlayPolicy.reset)}}});
    if (clear && validPlan) appendUniqueWarning(warning, description);
  }
}

void appendExclusionGroups(const app::ConfigurationPlan& plan, QList<ApplyPlanViewModel::ChangeGroup>& groups) {
  const auto appendPaths = [](ApplyPlanViewModel::ChangeGroup& group, const auto& paths, const bool added, const QString& description) {
    for (const auto& path : paths)
      group.items.append({QString::fromStdString(path), description, {}, added ? PresentationText::tr("Added") : PresentationText::tr("Removed"), true});
  };
  ApplyPlanViewModel::ChangeGroup files{PresentationText::tr("File exclusions"), QStringLiteral(":/icons/folder.svg"), {}};
  for (const auto& [drive, paths] : plan.changes.addFileExclusions) {
    for (const auto& path : paths)
      files.items.append({QString::fromStdString(plan.displayFileExclusionPath(drive, path)),
                          PresentationText::tr("Add this path to the next-session exclusions."),
                          {},
                          PresentationText::tr("Added"),
                          true});
  }
  for (const auto& [drive, paths] : plan.changes.removeFileExclusions) {
    for (const auto& path : paths)
      files.items.append({QString::fromStdString(plan.displayFileExclusionPath(drive, path)),
                          PresentationText::tr("Remove this path from the next-session exclusions."),
                          {},
                          PresentationText::tr("Removed"),
                          true});
  }
  if (!files.items.isEmpty()) groups.append(std::move(files));

  ApplyPlanViewModel::ChangeGroup registry{PresentationText::tr("Registry exclusions"), QStringLiteral(":/icons/registry.svg"), {}};
  for (const auto& path : plan.changes.addRegistryExclusions) {
    const auto key = QString::fromStdString(path);
    const bool stagingDependency = plan.staging && !plan.staging->after.isEmpty() && app::isFileStagingRegistryRoot(key);
    registry.items.append({key,
                           stagingDependency ? PresentationText::tr("File staging relies on this registry exclusion to preserve its list across restarts.")
                                             : PresentationText::tr("Add this key to the next-session exclusions."),
                           {},
                           stagingDependency ? PresentationText::tr("Built-in") : PresentationText::tr("Added"),
                           true});
  }
  appendPaths(registry, plan.changes.removeRegistryExclusions, false, PresentationText::tr("Remove this key from the next-session exclusions."));
  const auto& baseline = plan.snapshot.next;
  if (plan.changes.setPersistDomainSecretKey)
    registry.items.append({PresentationText::tr("Domain Secret Key persistence"),
                           {},
                           baseline.persistDomainSecretKey ? enabledText(*baseline.persistDomainSecretKey) : PresentationText::tr("Unknown"),
                           enabledText(*plan.changes.setPersistDomainSecretKey)});
  if (plan.changes.setPersistTSCAL)
    registry.items.append({PresentationText::tr("Terminal Services license persistence"),
                           {},
                           baseline.persistTSCAL ? enabledText(*baseline.persistTSCAL) : PresentationText::tr("Unknown"),
                           enabledText(*plan.changes.setPersistTSCAL)});
  if (!registry.items.isEmpty()) groups.append(std::move(registry));
}

void appendStagingGroup(const app::ConfigurationPlan& plan, QList<ApplyPlanViewModel::ChangeGroup>& groups, QString& warning) {
  if (!plan.hasStagingChanges()) return;
  ApplyPlanViewModel::ChangeGroup staging{PresentationText::tr("File staging"), QStringLiteral(":/icons/file_staging.svg"), {}};
  if (plan.staging->persistencePending && plan.staging->added().isEmpty() && plan.staging->removed().isEmpty()) {
    if (plan.staging->after.isEmpty())
      staging.items.append({PresentationText::tr("File staging"),
                            PresentationText::tr("Confirm that the saved staging list is empty before removing its registry exclusion."),
                            PresentationText::tr("Pending confirmation"), PresentationText::tr("Empty")});
    else
      staging.items.append({PresentationText::tr("File staging"), PresentationText::tr("File staging is saved after Apply"),
                            PresentationText::tr("Unavailable"), PresentationText::tr("Ready")});
  }
  for (auto entries = plan.staging->removed(); const auto& entry : std::as_const(entries))
    staging.items.append({entry.path, PresentationText::tr("Remove from automatic file staging after Apply."), {}, PresentationText::tr("Removed"), true});
  for (auto entries = plan.staging->added(); const auto& entry : std::as_const(entries))
    staging.items.append({entry.path, PresentationText::tr("Add to automatic file staging after Apply."), {}, PresentationText::tr("Added"), true});
  groups.append(std::move(staging));
  if (plan.staging->after.isEmpty())
    appendUniqueWarning(warning,
                        PresentationText::tr("Applying this plan clears the saved staging list and removes its registry exclusion when no longer required."));
}

void appendMaintenanceGroup(const app::ConfigurationPlan& plan, QList<ApplyPlanViewModel::ChangeGroup>& groups, QString& warning) {
  if (plan.maintenance.empty()) return;
  ApplyPlanViewModel::ChangeGroup maintenance{PresentationText::tr("Maintenance and recovery"), QStringLiteral(":/icons/settings.svg"), {}};
  const auto& requested = plan.maintenance;
  const auto& observed = plan.maintenanceSnapshot;
  const auto volumeName = [&](const QString& id) {
    if (const auto letter = plan.volumeDriveLetter(id.toStdString()); !letter.empty()) return QString::fromStdString(letter);
    return id;
  };
  if (requested.storageVolume) {
    maintenance.items.append({PresentationText::tr("Configure storage location"), PresentationText::tr("Will take effect at the next startup after applying."),
                              observed ? OverlayMaintenanceViewModel::storageLocationText(observed->storage.next) : PresentationText::tr("Unknown"),
                              volumeName(*requested.storageVolume)});
  }
  if (requested.hormEnabled)
    maintenance.items.append({PresentationText::tr("Hibernate once / resume many"), QStringLiteral("HORM"),
                              observed && observed->runtime.hormEnabled ? enabledText(*observed->runtime.hormEnabled) : PresentationText::tr("Unknown"),
                              enabledText(*requested.hormEnabled)});
  if (requested.fullCommit) {
    maintenance.items.append({PresentationText::tr("Full volume commit"),
                              PresentationText::tr("Applies to every protected volume; starts only when this draft is applied."),
                              PresentationText::tr("Not started"), PresentationText::tr("Will start when applied")});
    appendUniqueWarning(
        warning, PresentationText::tr(
                     "Applying this draft starts full volume commit. Saved changes cannot be undone by restarting, and new changes are saved until restart."));
  }
  if (!maintenance.items.isEmpty()) groups.append(std::move(maintenance));
}
}  // namespace

ApplyPlanViewModel::ApplyPlanViewModel(app::ConfigurationPlan plan, std::shared_ptr<app::ConfigurationActions> actions, app::TextFileWriter textFileWriter)
    : m_plan(std::move(plan)), m_actions(std::move(actions)), m_textFileWriter(std::move(textFileWriter)) {
  validateAndPrepareScripts();
  buildChangeGroups();
}

void ApplyPlanViewModel::validateAndPrepareScripts() {
  app::ConfigurationScript changeScript, targetScript;
  try {
    app::validateOverlayMaintenancePlan(m_plan);
    const auto validation = app::validateOverlayPolicyPlan(m_plan);
    m_validPlan = validation.valid();
    for (const auto& conflict : validation.conflicts) appendUniqueWarning(m_warning, OverlayAdvancedViewModel::conflictText(conflict.issue));
    if (m_validPlan) {
      auto scripts = app::configurationScripts(m_plan);
      changeScript = std::move(scripts.changes);
      targetScript = std::move(scripts.target);
    }
  } catch (const app::OverlayPolicyError&) {
    m_validPlan = false;
    appendUniqueWarning(
        m_warning,
        PresentationText::tr("The draft contains incompatible or unavailable overlay settings. Return to editing and correct the overlay configuration."));
  } catch (const app::MaintenanceValidationError& error) {
    m_validPlan = false;
    appendUniqueWarning(m_warning, maintenanceValidationText(error.issue()));
  } catch (const app::OperationError& error) {
    m_validPlan = false;
    appendUniqueWarning(m_warning, QString::fromUtf8(error.what()));
  } catch (const std::invalid_argument& error) {
    m_validPlan = false;
    appendUniqueWarning(m_warning, QString::fromUtf8(error.what()));
  }
  m_changeScript = std::make_shared<const app::ConfigurationScript>(std::move(changeScript));
  m_targetScript = std::make_shared<const app::ConfigurationScript>(std::move(targetScript));
  if (m_plan.changes.setOverlay.touchesTypeOrSize() && m_plan.snapshot.current.filter.enabled)
    appendUniqueWarning(m_warning, PresentationText::tr("Disable UWF and restart before changing the overlay type or maximum capacity."));
  m_canApply = m_validPlan && changeCount() > 0;
}

void ApplyPlanViewModel::buildChangeGroups() {
  const auto overlayTarget = app::configurationOverlayTarget(m_plan);
  appendProtectionGroup(m_plan, m_validPlan, overlayTarget, m_groups, m_warning);
  appendAdvancedGroup(m_plan, m_validPlan, overlayTarget, m_groups, m_warning);
  appendExclusionGroups(m_plan, m_groups);
  appendStagingGroup(m_plan, m_groups, m_warning);
  appendMaintenanceGroup(m_plan, m_groups, m_warning);
  for (int group = 0; group < m_groups.size(); ++group) {
    m_rows.append({group, -1});
    for (int entry = 0; entry < m_groups[group].items.size(); ++entry) m_rows.append({group, entry});
  }
}

int ApplyPlanViewModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : static_cast<int>(m_rows.size()) + 1; }
QVariant ApplyPlanViewModel::data(const QModelIndex& index, const int role) const {
  if (!index.isValid() || index.column() != 0 || index.row() < 0 || index.row() >= rowCount()) return {};
  if (index.row() == m_rows.size()) return role == KindRole ? QVariant(Commands) : QVariant{};
  const auto& row = m_rows[index.row()];
  const auto& group = m_groups[row.group];
  if (role == KindRole) return row.entry < 0 ? Heading : Entry;
  if (row.entry < 0) {
    if (role == Qt::DisplayRole || role == Qt::AccessibleTextRole) return group.title;
    if (role == Qt::DecorationRole) return group.icon;
    return {};
  }
  const auto& change = group.items[row.entry];
  switch (role) {
    case Qt::DisplayRole:
      return change.title;
    case Qt::AccessibleTextRole:
      return change.title + u'\n' + change.description + u'\n' + change.before + u'\n' + change.after;
    case DescriptionRole:
      return change.description;
    case BeforeRole:
      return change.before;
    case AfterRole:
      return change.after;
    case PathRole:
      return change.path;
    case LastRole:
      return row.entry + 1 == group.items.size();
    default:
      return {};
  }
}
Qt::ItemFlags ApplyPlanViewModel::flags(const QModelIndex& index) const { return index.isValid() ? Qt::ItemIsEnabled : Qt::NoItemFlags; }

QString ApplyPlanViewModel::changeCommandsText() const { return m_validPlan ? commandPreview(*m_changeScript) : m_warning; }
QString ApplyPlanViewModel::targetCommandsText() const { return m_validPlan ? commandPreview(*m_targetScript) : m_warning; }
QString ApplyPlanViewModel::exportRestrictionText(const ScriptScope scope) const {
  if (!m_validPlan) return m_warning;
  if (!script(scope)->exportSupported) return QString::fromStdString(app::configurationScriptExportRestriction(*script(scope)));
  if (hasStagingChanges()) return PresentationText::tr("File staging changes must be applied in UWF Manager and cannot be exported as uwfmgr commands.");
  if (!script(scope)->commands.empty()) return {};
  return script(scope)->omissions.empty() ? PresentationText::tr("No pending changes") : QString::fromStdString(app::configurationScriptScope(*script(scope)));
}
QString ApplyPlanViewModel::resultText() const {
  QStringList lines;
  const bool executionRan = m_result.succeededOperations() > 0 || m_result.failedOperations() > 0;
  for (const auto& receipt : m_result.steps) {
    if (const QString text = app::formatConfigurationStep(receipt); !text.isEmpty())
      lines.append(text);
    else if (executionRan && receipt.operation && receipt.outcome == app::ConfigurationStepOutcome::NotAttempted)
      lines.append(QStringLiteral("%1: %2").arg(describeConfigurationOperation(m_plan, *receipt.operation), PresentationText::tr("Not applied")));
    if (const auto* validationIssue = receipt.validationIssue()) lines.append(maintenanceValidationText(*validationIssue));
    const auto* maintenance = receipt.maintenanceDetail();
    if (!maintenance) continue;
    if (maintenance->allVolumeItems.empty()) continue;
    lines.append(QString{});
    for (const auto& item : maintenance->allVolumeItems) {
      const auto identity = QString::fromStdString(core::volumeIdentity(item.volumeId.toStdString()));
      QString name;
      QString driveLetter;
      bool observedVolume = false;
      if (maintenance->snapshot.storage.volumes) {
        const auto volume = std::ranges::find_if(*maintenance->snapshot.storage.volumes, [&](const auto& entry) {
          return QString::fromStdString(core::volumeIdentity(entry.id.toStdString())) == identity;
        });
        if (volume != maintenance->snapshot.storage.volumes->end()) {
          observedVolume = true;
          driveLetter = QString::fromStdString(drive::normalize(volume->driveLetter.toStdString()));
          name = volume->label.trimmed();
          if (!driveLetter.isEmpty()) name = name.isEmpty() ? driveLetter : QStringLiteral("%1 (%2)").arg(name, driveLetter);
        }
      }
      if (!observedVolume) {
        const auto planned = QString::fromStdString(m_plan.volumeDriveLetter(item.volumeId.toStdString()));
        const bool claimedByOtherObserved =
            !planned.isEmpty() && maintenance->snapshot.storage.volumes && std::ranges::any_of(*maintenance->snapshot.storage.volumes, [&](const auto& entry) {
              return QString::fromStdString(drive::normalize(entry.driveLetter.toStdString())) == planned &&
                     QString::fromStdString(core::volumeIdentity(entry.id.toStdString())) != identity;
            });
        if (!planned.isEmpty() && !claimedByOtherObserved) {
          driveLetter = planned;
          name = name.isEmpty() ? driveLetter : QStringLiteral("%1 (%2)").arg(name, driveLetter);
        }
      }
      if (name.isEmpty() || name.contains(identity, Qt::CaseInsensitive)) name = PresentationText::tr("Partition");
      const bool applied =
          item.error.isEmpty() && !item.failure && item.confirmedProtection && item.confirmedProtection == m_plan.maintenance.allVolumesProtected;
      const auto status = applied                                 ? PresentationText::tr("Applied")
                          : item.effect == app::WriteEffect::None ? PresentationText::tr("Not applied")
                                                                  : PresentationText::tr("Could not confirm");
      lines.append(QStringLiteral("%1 — %2").arg(name, status));
      if (driveLetter.isEmpty() && !item.volumeId.isEmpty()) lines.append(QStringLiteral("  %1").arg(item.volumeId));
      if (!item.error.isEmpty())
        for (auto details = item.error.split(u'\n'); const auto& detail : std::as_const(details)) lines.append(QStringLiteral("  %1").arg(detail));
    }
  }
  return lines.join(u'\n');
}

bool ApplyPlanViewModel::resultFailed() const { return m_result.failed(); }

bool ApplyPlanViewModel::canRestart() const { return m_result.anyWriteConfirmed(); }
bool ApplyPlanViewModel::canSafeRestart() const { return canRestart() && !m_applying && m_interaction.safeRestart; }
bool ApplyPlanViewModel::canDirectRestart() const { return canRestart() && !m_applying && m_interaction.directRestart; }
QString ApplyPlanViewModel::safeRestartRestriction() const {
  if (canSafeRestart()) return {};
  if (!m_interaction.safeRestart) return m_interaction.safeRestartRestriction;
  if (m_applying) return PresentationText::tr("Please wait for the operation to finish.");
  return {};
}
QString ApplyPlanViewModel::directRestartRestriction() const {
  return canDirectRestart() ? PresentationText::tr("Direct restart skips staged file commits.") : m_interaction.directRestartRestriction;
}

QString ApplyPlanViewModel::resultHeading() const {
  return resultFailed() ? PresentationText::tr("Some changes could not be applied") : PresentationText::tr("Configuration applied");
}

QString ApplyPlanViewModel::activationText() const { return activationTimingText(m_plan.activationTiming()); }

QString ApplyPlanViewModel::resultDescription() const {
  if (resultFailed())
    return m_result.anyWriteConfirmed() || m_result.reconciliationRequired() ? PresentationText::tr(
                                                                                   "Some changes may already have been written. The system state refreshes "
                                                                                   "automatically; reopen Review and apply to retry remaining changes.")
                                                                             : PresentationText::tr("No configuration changes were written. You can retry.");
  return m_result.anyWriteConfirmed() ? PresentationText::tr("The configuration has been written to the system.") + u'\n' + activationText()
                                      : PresentationText::tr("No configuration changes were needed.");
}

void ApplyPlanViewModel::setInteractionAvailability(InteractionAvailability availability) {
  if (m_interaction == availability) return;
  m_interaction = std::move(availability);
  m_availabilityNotificationPending = false;
  emit availabilityChanged();
}
void ApplyPlanViewModel::publishApplyingChanged() {
  const QPointer guard(this);
  // A tracked plan's owner can publish the resulting interaction change in its direct slot.
  m_availabilityNotificationPending = true;
  emit applyingChanged();
  if (guard && std::exchange(m_availabilityNotificationPending, false)) emit availabilityChanged();
}
void ApplyPlanViewModel::apply() {
  if (!canApply()) return;
  m_canApply = false;
  m_applying = true;
  const QPointer guard(this);
  publishApplyingChanged();
  if (!guard) return;
  app::ConfigurationActions::ApplyOperation operation;
  try {
    operation = m_actions->prepareApply(m_plan);
  } catch (const app::MaintenanceValidationError& error) {
    app::ConfigurationApplyResult result;
    app::ConfigurationStepResult failure{{}, app::ConfigurationStepOutcome::PreparationFailed};
    failure.failure = app::MaintenanceStepFailure{error.issue()};
    result.steps.push_back(std::move(failure));
    app::logConfigurationException("prepare", std::current_exception(), result);
    publishResult(std::move(result));
    return;
  } catch (const std::exception& error) {
    app::ConfigurationApplyResult result;
    result.steps.push_back({error.what(), app::ConfigurationStepOutcome::PreparationFailed});
    app::logConfigurationException("prepare", std::current_exception(), result);
    publishResult(std::move(result));
    return;
  } catch (...) {
    app::ConfigurationApplyResult result;
    result.steps.push_back(
        {PresentationText::tr("The operation failed with an unknown error.").toStdString(), app::ConfigurationStepOutcome::PreparationFailed});
    app::logConfigurationException("prepare", std::current_exception(), result);
    publishResult(std::move(result));
    return;
  }
  m_apply.start([operation = std::move(operation)](std::stop_token) { return operation(); },
                [this](AsyncResult<app::ConfigurationApplyResult> result) {
                  if (auto* value = std::get_if<app::ConfigurationApplyResult>(&result)) {
                    publishResult(std::move(*value));
                  } else {
                    app::ConfigurationApplyResult failure;
                    app::ConfigurationStepResult receipt{{}, app::ConfigurationStepOutcome::ExecutionFailed, app::WriteEffect::Uncertain};
                    try {
                      std::rethrow_exception(std::get<std::exception_ptr>(result));
                    } catch (const app::MaintenanceValidationError& error) {
                      receipt.outcome = app::ConfigurationStepOutcome::AdmissionFailed;
                      receipt.writeEffect = app::WriteEffect::None;
                      receipt.failure = app::MaintenanceStepFailure{error.issue()};
                    } catch (const app::OperationError& error) {
                      receipt.writeEffect = error.writeEffect();
                      receipt.description = error.what();
                    } catch (const std::exception& error) {
                      receipt.description = error.what();
                    } catch (...) {
                      receipt.description = PresentationText::tr("The operation failed with an unknown error.").toStdString();
                    }
                    failure.steps.push_back(std::move(receipt));
                    app::logConfigurationException("worker", std::get<std::exception_ptr>(result), failure);
                    publishResult(std::move(failure));
                  }
                });
}
void ApplyPlanViewModel::publishResult(app::ConfigurationApplyResult result) {
  const QPointer guard(this);
  app::completeConfigurationResult(result, m_plan);
  m_actions->completeApply(result);
  if (!guard) return;
  m_result = std::move(result);
  m_canApply = m_validPlan && !m_result.anyWriteConfirmed() && !m_result.reconciliationRequired();
  // Install the reconciliation gate before releasing the write gate.
  if (m_result.reconciliationRequired()) emit reconciliationRequired();
  if (!guard) return;
  m_applying = false;
  publishApplyingChanged();
  if (guard) emit resultChanged();
}

void ApplyPlanViewModel::exportFile(const QString& path, const ScriptScope scope) {
  if (m_export.isRunning()) return;
  if (!canExport(scope)) {
    emit exportFinished(path, 0, PresentationText::tr("Export failed"));
    return;
  }
  const auto selected = script(scope);
  auto content = QString::fromStdString(app::renderConfigurationScript(*selected));
  startTextFileExport(
      m_export, path, m_textFileWriter, [content = std::move(content)] { return content; },
      [this, path, count = static_cast<qsizetype>(selected->commands.size())](QString error) { emit exportFinished(path, count, error); });
  emit exportStarted();
}
}  // namespace uwf::presentation

#include "moc_ApplyPlanViewModel.cpp"
