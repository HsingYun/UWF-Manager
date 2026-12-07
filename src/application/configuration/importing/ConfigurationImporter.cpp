// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/configuration/importing/ConfigurationImporter.h"

#include <algorithm>
#include <array>
#include <exception>
#include <optional>
#include <stdexcept>
#include <utility>
#include <variant>

#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/configuration/editing/GlobalConfigurationEditor.h"
#include "application/configuration/editing/OverlayPolicyEditor.h"
#include "application/configuration/exclusions/ExclusionEditor.h"
#include "application/configuration/exclusions/ExclusionRules.h"
#include "application/configuration/volumes/VolumeConfigurationEditor.h"
#include "application/localization/ApplicationText.h"
#include "application/localization/OverlayTypeText.h"
#include "application/paths/PathPolicy.h"
#include "domain/uwf/contracts/Types.h"
#include "foundation/paths/DriveLetter.h"

namespace uwf::app {

namespace {

enum class ImportField : std::size_t {
  Filter,
  OverlayType,
  MaximumSize,
  WarningThreshold,
  CriticalThreshold,
  Passthrough,
  Persistent,
  ReadOnlyMedia,
  Reset,
  Count
};
using ImportValue = std::variant<bool, core::OverlayType, uint32_t>;
struct ImportFieldState {
  std::optional<ImportValue> value;
  // An option may retain its value through a structural change only because
  // its explicit intent supplies a write after that change.
  bool operationPending = false;
};
using ImportValues = std::array<ImportFieldState, static_cast<std::size_t>(ImportField::Count)>;

struct ImportCommandEffect {
  qsizetype reportIndex;
  ImportField field;
  ImportValue requested;
  std::optional<ImportValue> before;
  bool changed;
};

std::optional<ImportField> commandField(const UwfmgrKind kind) {
  switch (kind) {
    case UwfmgrKind::FilterEnable:
    case UwfmgrKind::FilterDisable:
      return ImportField::Filter;
    case UwfmgrKind::OverlaySetType:
      return ImportField::OverlayType;
    case UwfmgrKind::OverlaySetSize:
      return ImportField::MaximumSize;
    case UwfmgrKind::OverlaySetWarningThreshold:
      return ImportField::WarningThreshold;
    case UwfmgrKind::OverlaySetCriticalThreshold:
      return ImportField::CriticalThreshold;
    case UwfmgrKind::OverlaySetPassthrough:
      return ImportField::Passthrough;
    case UwfmgrKind::OverlaySetPersistent:
      return ImportField::Persistent;
    case UwfmgrKind::OverlaySetReadOnlyMedia:
      return ImportField::ReadOnlyMedia;
    case UwfmgrKind::OverlayResetPersistentState:
      return ImportField::Reset;
    default:
      return std::nullopt;
  }
}

std::optional<OverlayPolicyField> policyField(const ImportField field) {
  switch (field) {
    case ImportField::Passthrough:
      return OverlayPolicyField::Passthrough;
    case ImportField::Persistent:
      return OverlayPolicyField::Persistent;
    case ImportField::ReadOnlyMedia:
      return OverlayPolicyField::ReadOnlyMedia;
    case ImportField::Reset:
      return OverlayPolicyField::Reset;
    default:
      return std::nullopt;
  }
}

ImportValues globalValues(const GlobalConfigurationEditor& global) {
  ImportValues result;
  const auto& draft = global.draft();
  const auto& overlay = draft.overlay;
  result[static_cast<std::size_t>(ImportField::Filter)].value = draft.filterEnabled;
  result[static_cast<std::size_t>(ImportField::OverlayType)].value = overlay.type;
  result[static_cast<std::size_t>(ImportField::MaximumSize)].value = overlay.maximumSizeMb;
  result[static_cast<std::size_t>(ImportField::WarningThreshold)].value = overlay.warningThresholdMb;
  result[static_cast<std::size_t>(ImportField::CriticalThreshold)].value = overlay.criticalThresholdMb;
  return result;
}

ImportValues configurationValues(const GlobalConfigurationEditor& global, const OverlayPolicyEditor& policy) {
  auto result = globalValues(global);
  const auto edit = policy.beginEdit();
  const auto& observedType = policy.baseline().next.overlayType;
  const bool typeObserved = observedType.isAvailable();
  const auto targetType = policy.targetType(edit);
  // An uninitialized policy editor must not replace a known global value.
  // A shared storage selection supplies its own Disk target without a getter.
  if ((typeObserved || edit.maintenance.storageVolume) && targetType != core::OverlayType::Unknown)
    result[static_cast<std::size_t>(ImportField::OverlayType)].value = targetType;
  const auto& values = edit.values;
  const auto changes = policy.pendingChanges();
  for (const auto field : {ImportField::Passthrough, ImportField::Persistent, ImportField::ReadOnlyMedia, ImportField::Reset}) {
    auto& state = result[static_cast<std::size_t>(field)];
    const auto option = *policyField(field);
    if (const auto value = OverlayPolicyEditor::value(values, option)) state.value = *value;
    state.operationPending = OverlayPolicyEditor::value(changes, option).has_value();
  }
  return result;
}

std::optional<ImportValue> requestedValue(const ImportField field, const UwfmgrKind kind, const QString& argument) {
  if (field == ImportField::Filter) return kind == UwfmgrKind::FilterEnable;
  if (field == ImportField::OverlayType) return argument == QStringLiteral("Disk") ? core::OverlayType::Disk : core::OverlayType::RAM;
  bool valid = false;
  const auto number = argument.toUInt(&valid);
  return valid ? std::optional<ImportValue>{number} : std::nullopt;
}

GlobalEditResult applyGlobalValue(GlobalConfigurationEditor& editor, const ImportField field, const ImportValue& value) {
  switch (field) {
    case ImportField::Filter:
      return editor.importFilterEnabled(std::get<bool>(value));
    case ImportField::OverlayType:
      return editor.importOverlayType(std::get<core::OverlayType>(value));
    case ImportField::MaximumSize:
      return editor.importOverlayMaxMb(std::get<uint32_t>(value));
    case ImportField::WarningThreshold:
      return editor.importOverlayWarnMb(std::get<uint32_t>(value));
    case ImportField::CriticalThreshold:
      return editor.importOverlayCritMb(std::get<uint32_t>(value));
    default:
      break;
  }
  throw std::logic_error("invalid global import field");
}

QString fieldName(const ImportField field) {
  switch (field) {
    case ImportField::Filter:
      return ApplicationText::tr("Write protection");
    case ImportField::OverlayType:
      return ApplicationText::tr("Overlay type");
    case ImportField::MaximumSize:
      return ApplicationText::tr("maximum capacity");
    case ImportField::WarningThreshold:
      return ApplicationText::tr("warning threshold");
    case ImportField::CriticalThreshold:
      return ApplicationText::tr("critical threshold");
    case ImportField::Passthrough:
      return ApplicationText::tr("Freespace Passthrough");
    case ImportField::Persistent:
      return ApplicationText::tr("Persistent Overlay");
    case ImportField::ReadOnlyMedia:
      return ApplicationText::tr("Read-Only Media mode");
    case ImportField::Reset:
      return ApplicationText::tr("Clear persistent data on next startup");
    case ImportField::Count:
      break;
  }
  throw std::logic_error("invalid global import field");
}

QString valueText(const ImportValue& value) {
  if (const auto* enabled = std::get_if<bool>(&value)) return *enabled ? ApplicationText::tr("Enabled") : ApplicationText::tr("Disabled");
  if (const auto* type = std::get_if<core::OverlayType>(&value)) return overlayTypeText(*type);
  return QString::number(std::get<uint32_t>(value)) + QStringLiteral(" MB");
}

void describeEffect(ImportResult& report, const ImportCommandEffect& effect, const ImportFieldState& initial, const ImportFieldState& finalState,
                    const bool latest) {
  const auto& actual = *finalState.value;
  const auto name = fieldName(effect.field);
  const auto requested = valueText(effect.requested);
  const auto final = valueText(actual);
  const bool operationChanged = finalState.operationPending != initial.operationPending;
  if (!latest) {
    // Report overwritten commands without presenting their requested value as pending.
    const bool changed = effect.changed && (effect.requested != effect.before || (effect.requested == actual && operationChanged));
    report.status = changed ? ImportResult::Status::Success : ImportResult::Status::Duplicate;
    report.detail = ApplicationText::tr("Requested %1 → %2; replaced by a later command. Final draft value → %3").arg(name, requested, final);
    return;
  }

  const bool changed = effect.changed && (actual != effect.before || operationChanged) && (actual != initial.value || operationChanged);
  report.status = changed ? ImportResult::Status::Success : ImportResult::Status::Duplicate;
  if (actual != effect.requested) {
    report.detail = ApplicationText::tr("Final draft %1 → %2 (requested %3)").arg(name, final, requested);
  } else {
    report.detail = ApplicationText::tr("Final draft %1 → %2").arg(name, final);
  }
  if (actual == initial.value && finalState.operationPending == initial.operationPending)
    report.detail += QStringLiteral(" — ") + ApplicationText::tr("No net change for this setting");
}

using VolumeConfigurationEditors = std::vector<std::shared_ptr<VolumeConfigurationEditor>>;

std::shared_ptr<VolumeConfigurationEditor> findVolumeEditor(const VolumeConfigurationEditors& editors, const QString& target) {
  if (target.isEmpty()) return {};
  const auto identity = compat::parseVolumeId(target.toStdString());
  // A GUID selects the stored Next configuration directly. Physical lookup is
  // used only for a known volume that does not have a Next registration yet.
  if (identity) {
    for (const auto& editor : editors)
      if (compat::parseVolumeId(editor->configurationVolumeId().toStdString()) == identity) return editor;
    for (const auto& editor : editors)
      if (editor->configurationVolumeId().isEmpty() && compat::parseVolumeId(editor->volumeIdentity().toStdString()) == identity) return editor;
    return {};
  }
  for (const auto& editor : editors)
    if (editor->driveLetter().compare(target, Qt::CaseInsensitive) == 0) return editor;
  return {};
}

ImportResult outcomeToRow(const app::UwfmgrCommand& c, ExclusionImportOutcome o, const QString& kindLabel) {
  ImportResult r;
  r.lineNo = c.sourceLineNo;
  r.lineText = QString::fromStdString(c.rawLine).trimmed();
  switch (o) {
    case ExclusionImportOutcome::Applied:
      r.status = ImportResult::Status::Success;
      r.detail = ApplicationText::tr("Updated the %1 draft").arg(kindLabel);
      break;
    case ExclusionImportOutcome::NoOp:
      r.status = ImportResult::Status::Duplicate;
      r.detail = ApplicationText::tr("Already in the target state — no-op");
      break;
    case ExclusionImportOutcome::RejectedNotOnVolume:
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("Path is not on this volume, or this volume does not support file exclusions (e.g. exFAT / ReFS)");
      break;
    case ExclusionImportOutcome::RejectedForbidden:
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("This path cannot be added as an exclusion.");
      break;
    case ExclusionImportOutcome::RejectedConflict:
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("The path overlaps an existing file staging entry");
      break;
    case ExclusionImportOutcome::RejectedMissingVolume:
      r.status = ImportResult::Status::Failed;
      r.detail = QString::fromStdString(fileExclusionTargetRequirement());
      break;
    case ExclusionImportOutcome::RejectedRequired:
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("The registry exclusion is required while File staging contains saved entries");
      break;
    case ExclusionImportOutcome::RejectedReadOnly:
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("Read-only");
      break;
    case ExclusionImportOutcome::RejectedUnknownBaseline:
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("The volume's next-session configuration could not be confirmed. Refresh before removing exclusions.");
      break;
  }
  return r;
}

std::optional<QString> maintenanceCommandLabel(const UwfmgrKind kind) {
  switch (kind) {
    case UwfmgrKind::FilterEnableHorm:
    case UwfmgrKind::FilterDisableHorm:
      return ApplicationText::tr("Hibernate once / resume many") + QStringLiteral(" (HORM)");
    case UwfmgrKind::OverlayCommit:
      return ApplicationText::tr("Full volume commit");
    case UwfmgrKind::VolumeCreateSwapfile:
      return ApplicationText::tr("Configure storage location");
    default:
      return std::nullopt;
  }
}

ExclusionImportOutcome stageAllVolumes(OverlayMaintenanceEditor& maintenance, const std::vector<std::shared_ptr<VolumeConfigurationEditor>>& targets) {
  const auto before = maintenance.draft().allVolumesProtected;
  const bool overrides = std::ranges::any_of(targets, [](const auto& editor) {
    const auto& draft = editor->status()->draft();
    return draft.pendingProtection() && draft.bulkReplacesRequestedProtection(draft.bulkProtection);
  });
  if (!maintenance.stageAllVolumesProtection(true)) return ExclusionImportOutcome::RejectedReadOnly;
  return before == true && !overrides ? ExclusionImportOutcome::NoOp : ExclusionImportOutcome::Applied;
}

ExclusionImportOutcome stageMaintenance(OverlayMaintenanceEditor& maintenance, const UwfmgrCommand& command) {
  const auto before = maintenance.draft();
  bool accepted = false;
  switch (command.kind) {
    case UwfmgrKind::FilterEnableHorm:
    case UwfmgrKind::FilterDisableHorm:
      accepted = command.args.empty() && maintenance.stageHorm(command.kind == UwfmgrKind::FilterEnableHorm);
      break;
    case UwfmgrKind::OverlayCommit:
      accepted = command.args.empty() && maintenance.stageFullCommit();
      break;
    case UwfmgrKind::VolumeCreateSwapfile: {
      if (command.args.size() != 1 || !maintenance.canCreateSwap()) return ExclusionImportOutcome::RejectedReadOnly;
      const auto identity = compat::parseVolumeId(command.args.front());
      const auto letter = drive::normalize(command.args.front());
      std::optional<QString> target;
      // Resolve against observed physical inventory only; saved Next
      // drive aliases cannot select a runtime storage host.
      if (const auto& volumes = maintenance.snapshot().storage.volumes) {
        for (const auto& volume : *volumes) {
          const auto candidate = compat::parseVolumeId(volume.id.toStdString());
          if (!candidate || (identity ? candidate != identity : letter.empty() || drive::normalize(volume.driveLetter.toStdString()) != letter)) continue;
          if (target && compat::parseVolumeId(target->toStdString()) != candidate) return ExclusionImportOutcome::RejectedMissingVolume;
          target = volume.id;
        }
      }
      if (!target) return ExclusionImportOutcome::RejectedMissingVolume;
      accepted = maintenance.stageStorageLocation(*target);
      break;
    }
    default:
      return ExclusionImportOutcome::RejectedReadOnly;
  }
  if (!accepted) return ExclusionImportOutcome::RejectedReadOnly;
  return before == maintenance.draft() ? ExclusionImportOutcome::NoOp : ExclusionImportOutcome::Applied;
}

ImportResult evaluateMaintenanceCommand(const UwfmgrCommand& command, const QString& label, const bool sessionEditingAllowed,
                                        OverlayMaintenanceEditor& maintenance, GlobalConfigurationEditor& global) {
  ImportResult r;
  r.lineNo = command.sourceLineNo;
  r.lineText = QString::fromStdString(command.rawLine).trimmed();
  try {
    const auto outcome = sessionEditingAllowed ? stageMaintenance(maintenance, command) : ExclusionImportOutcome::RejectedReadOnly;
    if (outcome == ExclusionImportOutcome::Applied) global.setDiskStorageStaged(maintenance.draft().storageVolume.has_value());
    if (outcome == ExclusionImportOutcome::RejectedMissingVolume) {
      const auto volume = command.args.empty() ? QString{} : QString::fromStdString(command.args.front());
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("Unknown volume %1 (no matching volume configuration)").arg(volume);
    } else {
      r = outcomeToRow(command, outcome, label);
    }
  } catch (const std::exception& error) {
    r.status = ImportResult::Status::Failed;
    r.detail = QString::fromUtf8(error.what());
  }
  return r;
}

ImportResult evaluateOverlayPolicyCommand(const UwfmgrCommand& command, const ImportField field, const OverlayPolicyField policyTarget, const QString& argument,
                                          OverlayPolicyEditor& policy, const qsizetype reportIndex, QList<ImportCommandEffect>& effects) {
  ImportResult r;
  r.lineNo = command.sourceLineNo;
  r.lineText = QString::fromStdString(command.rawLine).trimmed();
  const auto& baseline = policy.baseline();
  const bool readable = policyTarget == OverlayPolicyField::Reset ? baseline.resetMode().has_value() : baseline.next.flags.isAvailable();
  if (!readable || command.args.size() != 1 || (argument != QStringLiteral("on") && argument != QStringLiteral("off"))) {
    r.status = ImportResult::Status::Failed;
    r.detail = ApplicationText::tr("The overlay configuration could not be read. Refresh before editing.");
  } else if (!policy.editingAllowed()) {
    r.status = ImportResult::Status::Failed;
    r.detail = ApplicationText::tr("Read-only");
  } else {
    OverlayPolicyDelta delta;
    const bool value = argument == QStringLiteral("on");
    OverlayPolicyEditor::setValue(delta, policyTarget, value);
    const auto edit = policy.beginEdit();
    const auto before = OverlayPolicyEditor::value(edit.values, policyTarget);
    const bool changed = OverlayPolicyEditor::value(edit.intent, policyTarget) != value;
    if (!policy.importChanges(delta)) {
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("The overlay configuration could not be read. Refresh before editing.");
      return r;
    }
    effects.append({reportIndex, field, value, before, changed});
    r.status = changed ? ImportResult::Status::Success : ImportResult::Status::Duplicate;
  }
  return r;
}

ImportResult evaluateGlobalCommand(const UwfmgrCommand& command, const ImportField field, const QString& argument, GlobalConfigurationEditor& global,
                                   OverlayPolicyEditor& policy, const qsizetype reportIndex, QList<ImportCommandEffect>& effects) {
  ImportResult r;
  r.lineNo = command.sourceLineNo;
  r.lineText = QString::fromStdString(command.rawLine).trimmed();
  const auto requested = requestedValue(field, command.kind, argument);
  if (!requested) {
    r.status = ImportResult::Status::Failed;
    r.detail = ApplicationText::tr("Invalid size value: %1").arg(argument);
    return r;
  }
  const auto before = globalValues(global);
  const auto result = applyGlobalValue(global, field, *requested);
  if (result.outcome == GlobalEditOutcome::Rejected) {
    r.status = ImportResult::Status::Failed;
    r.detail = result.reason;
    return r;
  }
  policy.setOverlayChanges(global.pendingOverlay());
  const bool changed = result.outcome == GlobalEditOutcome::Applied;
  effects.append({reportIndex, field, *requested, before[static_cast<std::size_t>(field)].value, changed});
  r.status = changed ? ImportResult::Status::Success : ImportResult::Status::Duplicate;
  return r;
}

ImportResult evaluateVolumeProtectionCommand(const UwfmgrCommand& command, const QString& argument, const VolumeConfigurationEditors& volumeEditors) {
  ImportResult r;
  r.lineNo = command.sourceLineNo;
  r.lineText = QString::fromStdString(command.rawLine).trimmed();
  auto editor = findVolumeEditor(volumeEditors, argument);
  if (!editor) {
    r.status = ImportResult::Status::Failed;
    r.detail = ApplicationText::tr("Unknown volume %1 (no matching volume configuration)").arg(argument);
    return r;
  }
  if (!editor->protectionEditingAllowed()) {
    r.status = ImportResult::Status::Failed;
    r.detail = ApplicationText::tr("Read-only");
    return r;
  }
  const bool want = command.kind == app::UwfmgrKind::VolumeProtect;
  const bool changed = editor->importProtect(want, argument);
  const QString volumeLabel = editor->driveLetter().isEmpty() ? argument : editor->driveLetter();
  r.status = changed ? ImportResult::Status::Success : ImportResult::Status::Duplicate;
  r.detail = changed ? ApplicationText::tr("Updated volume %1 protection draft → %2").arg(volumeLabel, valueText(ImportValue{want}))
                     : ApplicationText::tr("Volume %1 is already in the target protection state").arg(volumeLabel);
  return r;
}

ImportResult evaluateFileExclusionCommand(const UwfmgrCommand& command, const QString& argument, const VolumeConfigurationEditors& volumeEditors,
                                          const std::map<std::string, ConfigurationImporter::ResolvedDrive>& resolvedDrives,
                                          const DriveResolver& resolveDrive) {
  ImportResult r;
  r.lineNo = command.sourceLineNo;
  r.lineText = QString::fromStdString(command.rawLine).trimmed();
  if (command.kind == app::UwfmgrKind::FileAddExclusion && argument.contains(u'/')) {
    r.status = ImportResult::Status::Failed;
    r.detail = fileExclusionRejectionReason(argument, {});
    return r;
  }
  const QString native = paths::windowsSeparators(argument);
  const auto target = paths::splitVolumeFilePath(argument);
  std::shared_ptr<VolumeConfigurationEditor> editor;
  QString pattern = argument;
  if (target && compat::parseVolumeId(target->volume)) {
    // The explicit GUID selects the configuration in memory. Only its
    // address changes for the editor; the original pattern stays literal.
    const auto identity = QString::fromStdString(target->volume);
    editor = findVolumeEditor(volumeEditors, identity);
    if (!editor) {
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("Unknown volume %1 (no matching volume configuration)").arg(identity);
      return r;
    }
    if (!editor->driveLetter().isEmpty()) pattern = editor->driveLetter() + target->relativePath;
  } else {
    QString dl;
    const std::string nativeStd = native.toStdString();
    if (const auto resolved = resolvedDrives.find(nativeStd); resolved != resolvedDrives.end()) {
      if (!resolved->second.error.empty()) {
        r.status = ImportResult::Status::Failed;
        r.detail = ApplicationText::tr("Failed to resolve the volume for path %1: %2").arg(native, QString::fromStdString(resolved->second.error));
        return r;
      }
      dl = QString::fromStdString(resolved->second.driveLetter);
    } else {
      try {
        dl = QString::fromStdString(resolveDrive(nativeStd));
      } catch (const std::exception& error) {
        r.status = ImportResult::Status::Failed;
        r.detail = ApplicationText::tr("Failed to resolve the volume for path %1: %2").arg(native, QString::fromUtf8(error.what()));
        return r;
      }
    }
    if (dl.isEmpty()) {
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("Path %1 has no drive letter; its volume tab cannot be identified.").arg(native);
      return r;
    }
    editor = findVolumeEditor(volumeEditors, dl);
    if (!editor) {
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("No UWF-eligible disk for drive letter %1").arg(dl);
      return r;
    }
    if (target) pattern = QString::fromStdString(target->volume) + target->relativePath;
  }
  const auto outcome = command.kind == app::UwfmgrKind::FileAddExclusion ? editor->importAddFileExclusion(pattern) : editor->importRemoveFileExclusion(pattern);
  return outcomeToRow(command, outcome, ApplicationText::tr("file exclusion"));
}

}  // namespace

QList<ImportResult> ConfigurationImporter::evaluate(const std::shared_ptr<ConfigurationEditSession::State>& state, const QList<UwfmgrCommand>& cmds,
                                                    const PreparedBatch& prepared, const std::stop_token stop) {
  const auto volumeEditors = state->editors();
  auto& global = *state->globalEditor;
  auto& registry = *state->registryEditor;
  auto& policy = *state->policy;
  auto& maintenance = *state->maintenance;
  const bool sessionEditingAllowed = state->editingAllowed && !state->resetting && !state->pendingRebase;
  QList<ImportResult> out;
  out.reserve(cmds.size());
  QList<ImportCommandEffect> effects;
  const auto initial = configurationValues(global, policy);
  bool previousAccepted = false;
  const auto appendResult = [&](ImportResult result) {
    previousAccepted = result.status == ImportResult::Status::Success || result.status == ImportResult::Status::Duplicate;
    out.append(std::move(result));
  };

  // Apply commands in order; reverse operations must not be deduplicated across the batch.
  for (const auto& c : cmds) {
    if (stop.stop_requested()) return {};
    ImportResult r;
    r.lineNo = c.sourceLineNo;
    r.lineText = QString::fromStdString(c.rawLine).trimmed();

    if (c.parseError == app::ParseError::Comment) continue;

    if (c.requiresPrevious && !previousAccepted) {
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("Skipped because a prerequisite operation failed or could not be confirmed.");
      appendResult(std::move(r));
      continue;
    }

    if (c.parseError != app::ParseError::None) {
      r.status = c.parseError == app::ParseError::Unsupported ? ImportResult::Status::Unsupported : ImportResult::Status::Failed;
      r.detail = parseErrorMessage(c.parseError, QString::fromStdString(c.parseErrorContext));
      appendResult(std::move(r));
      continue;
    }

    // Disabling HORM remains available while HORM locks ordinary configuration.
    if (const auto label = maintenanceCommandLabel(c.kind)) {
      appendResult(evaluateMaintenanceCommand(c, *label, sessionEditingAllowed, maintenance, global));
      continue;
    }

    const auto field = commandField(c.kind);
    const auto policyTarget = field ? policyField(*field) : std::nullopt;
    if (field && !policyTarget && !global.available()) {
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("Global configuration is unavailable; the command was not queued.");
      appendResult(std::move(r));
      continue;
    }

    // Check session admission even when the destination subeditor is independently writable.
    if (!global.editingAllowed()) {
      r.status = ImportResult::Status::Failed;
      r.detail = ApplicationText::tr("Read-only");
      appendResult(std::move(r));
      continue;
    }

    const QString a0 = c.args.empty() ? QString{} : QString::fromStdString(c.args[0]);

    if (policyTarget) {
      appendResult(evaluateOverlayPolicyCommand(c, *field, *policyTarget, a0, policy, out.size(), effects));
      continue;
    }
    if (field) {
      appendResult(evaluateGlobalCommand(c, *field, a0, global, policy, out.size(), effects));
      continue;
    }

    switch (c.kind) {
      case app::UwfmgrKind::VolumeProtectAll:
        try {
          const auto outcome = stageAllVolumes(maintenance, volumeEditors);
          if (outcome != ExclusionImportOutcome::RejectedReadOnly) ConfigurationEditSession::updateBulkProtection(state, true);
          r = outcomeToRow(c, outcome, ApplicationText::tr("Volume protection"));
        } catch (const std::exception& error) {
          r.status = ImportResult::Status::Failed;
          r.detail = QString::fromUtf8(error.what());
        }
        break;
      case app::UwfmgrKind::VolumeProtect:
      case app::UwfmgrKind::VolumeUnprotect:
        r = evaluateVolumeProtectionCommand(c, a0, volumeEditors);
        break;
      case app::UwfmgrKind::FileAddExclusion:
      case app::UwfmgrKind::FileRemoveExclusion:
        r = evaluateFileExclusionCommand(c, a0, volumeEditors, prepared.resolvedDrives, state->resolveDrive);
        break;
      case app::UwfmgrKind::RegistryAddExclusion:
      case app::UwfmgrKind::RegistryRemoveExclusion: {
        const auto outcome = c.kind == app::UwfmgrKind::RegistryAddExclusion ? registry.importAdd(a0) : registry.importRemove(a0);
        r = outcomeToRow(c, outcome, ApplicationText::tr("registry exclusion"));
        break;
      }
      case app::UwfmgrKind::Unknown:
      default:
        r.status = ImportResult::Status::Unsupported;
        r.detail = ApplicationText::tr("Unsupported command");
        break;
    }
    appendResult(std::move(r));
  }

  // Normalize once after the batch so intermediate thresholds do not clamp later targets.
  global.finishImport();
  policy.setOverlayChanges(global.pendingOverlay());
  // Type/storage side effects can change the meaning of an earlier option
  // command. Settle every field against the complete draft after normalization.
  const auto final = configurationValues(global, policy);
  std::array<std::optional<qsizetype>, static_cast<std::size_t>(ImportField::Count)> latestRow{};
  for (auto effect = effects.crbegin(); effect != effects.crend(); ++effect) {
    auto& report = out[effect->reportIndex];
    const auto index = static_cast<std::size_t>(effect->field);
    if (!final[index].value) {
      report.status = ImportResult::Status::Failed;
      report.detail = ApplicationText::tr("The overlay configuration could not be read. Refresh before editing.");
      continue;
    }
    const bool latest = !latestRow[index].has_value();
    if (latest) latestRow[index] = effect->reportIndex;
    describeEffect(report, *effect, initial[index], final[index], latest);
  }
  const auto appendImplicitAdjustment = [&](const ImportField cause, const ImportField adjusted) {
    const auto causeRow = latestRow[static_cast<std::size_t>(cause)];
    const auto adjustedIndex = static_cast<std::size_t>(adjusted);
    if (!causeRow || latestRow[adjustedIndex] || !final[adjustedIndex].value || final[adjustedIndex].value == initial[adjustedIndex].value) return;
    out[*causeRow].detail += QStringLiteral("; ") + ApplicationText::tr("Final draft %1 → %2").arg(fieldName(adjusted), valueText(*final[adjustedIndex].value));
  };
  appendImplicitAdjustment(ImportField::OverlayType, ImportField::MaximumSize);
  appendImplicitAdjustment(ImportField::CriticalThreshold, ImportField::WarningThreshold);
  return out;
}

}  // namespace uwf::app
