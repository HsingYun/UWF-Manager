// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include <exception>
#include <utility>
#include <vector>

#include "application/configuration/importing/ConfigurationImporter.h"
#include "application/localization/ApplicationText.h"
#include "application/paths/ExclusionCoverage.h"
#include "application/paths/PathPolicy.h"
#include "domain/uwf/contracts/Types.h"

namespace uwf::app {
namespace {
struct ExclusionChangeSnapshot {
  QSet<QString> added, removed;
  std::optional<bool> domainSecretKey, tscal;

  [[nodiscard]] static ExclusionChangeSnapshot capture(const ExclusionDraft& draft) {
    return {draft.added(), draft.removed(), draft.domainSecretKey.pendingNext, draft.tscal.pendingNext};
  }
  [[nodiscard]] bool differs(const ExclusionDraft& after) const {
    return added != after.added() || removed != after.removed() || domainSecretKey != after.domainSecretKey.pendingNext || tscal != after.tscal.pendingNext;
  }
};

struct PreparedVolumeTarget {
  QString driveLetter;
  std::optional<std::string> configVolumeId;
  std::optional<std::string> volumeId;
  std::string fileVolumeId;
  bool supportsFileOperations = false;
  std::shared_ptr<const FileStagingConflictIndex> conflictIndex;
};

std::optional<std::size_t> matchPreparedVolume(const std::vector<PreparedVolumeTarget>& volumes, const QString& target) {
  if (target.isEmpty()) return std::nullopt;
  if (const auto identity = compat::parseVolumeId(target.toStdString())) {
    for (std::size_t i = 0; i < volumes.size(); ++i)
      if (volumes[i].configVolumeId == identity) return i;
    for (std::size_t i = 0; i < volumes.size(); ++i)
      if (!volumes[i].configVolumeId && volumes[i].volumeId == identity) return i;
    return std::nullopt;
  }
  for (std::size_t i = 0; i < volumes.size(); ++i)
    if (volumes[i].driveLetter.compare(target, Qt::CaseInsensitive) == 0) return i;
  return std::nullopt;
}

QString preparedAbsoluteFilePath(const PreparedVolumeTarget& volume, const QString& path) {
  if (!volume.driveLetter.isEmpty()) return qualifyFileExclusionPath(path, volume.driveLetter);
  if (!volume.fileVolumeId.empty() && path.startsWith(u'\\') && !path.startsWith(QStringLiteral("\\\\")))
    return paths::volumeFilePath({volume.fileVolumeId, path});
  return path;
}
}  // namespace

ImportOperation ConfigurationEditSession::prepareImport() const { return ConfigurationImporter::prepare(m_state); }

ImportOperation ConfigurationImporter::prepare(const std::shared_ptr<ConfigurationEditSession::State>& retained) {
  const auto& state = *retained;
  const bool rootRequired = state.registryEditor->fileStagingRegistryRootRequired();
  const bool canResolve = state.globalEditor->editingAllowed();
  const bool sessionEditingAllowed = state.editingAllowed && !state.resetting && !state.pendingRebase;
  auto resolveDrive = state.resolveDrive;
  std::vector<PreparedVolumeTarget> volumes;
  if (canResolve) {
    const auto editors = state.editors();
    volumes.reserve(editors.size());
    for (const auto& editor : editors) {
      volumes.push_back({.driveLetter = editor->driveLetter(),
                         .configVolumeId = compat::parseVolumeId(editor->configurationVolumeId().toStdString()),
                         .volumeId = compat::parseVolumeId(editor->volumeIdentity().toStdString()),
                         .fileVolumeId = editor->files()->fileVolumeId(),
                         .supportsFileOperations = core::supportsFileOverlayOperations(editor->volume().support),
                         .conflictIndex = editor->fileConflicts().conflictIndex()});
    }
  }

  return [owner = std::weak_ptr<ConfigurationEditSession::State>(retained), revision = state.editRevision, topology = state.volumeGeneration, rootRequired,
          canResolve, sessionEditingAllowed, resolveDrive = std::move(resolveDrive),
          volumes = std::move(volumes)](const QList<UwfmgrCommand>& commands, std::stop_token stop) {
    if (stop.stop_requested()) return PreparedImport{[] { return std::nullopt; }};
    // Path resolution and staging-conflict scans run off the UI thread with full
    // stop_token cancellation; QObject draft edits and ApplicationText::tr() run
    // atomically on the session owner thread after verifying baseline revision.
    PreparedBatch prepared;
    prepared.volumeConflicts.resize(volumes.size());
    if (canResolve) {
      for (const auto& command : commands) {
        if (stop.stop_requested()) return PreparedImport{[] { return std::nullopt; }};
        if (command.parseError != ParseError::None) continue;
        if (command.kind != UwfmgrKind::FileAddExclusion && command.kind != UwfmgrKind::FileRemoveExclusion) continue;
        const QString argument = command.args.empty() ? QString{} : QString::fromStdString(command.args[0]);
        if (command.kind == UwfmgrKind::FileAddExclusion && argument.contains(u'/')) continue;
        const auto target = paths::splitVolumeFilePath(argument);
        std::optional<std::size_t> volumeIndex;
        QString pattern = argument;
        if (target && compat::parseVolumeId(target->volume)) {
          volumeIndex = matchPreparedVolume(volumes, QString::fromStdString(target->volume));
          if (volumeIndex && !volumes[*volumeIndex].driveLetter.isEmpty()) pattern = volumes[*volumeIndex].driveLetter + target->relativePath;
        } else {
          const std::string native = paths::windowsSeparators(argument).toStdString();
          auto resolved = prepared.resolvedDrives.find(native);
          if (resolved == prepared.resolvedDrives.end()) {
            try {
              resolved = prepared.resolvedDrives.emplace(native, ResolvedDrive{resolveDrive(native), {}}).first;
            } catch (const std::exception& error) {
              resolved = prepared.resolvedDrives.emplace(native, ResolvedDrive{{}, error.what()}).first;
            }
          }
          if (resolved->second.error.empty() && !resolved->second.driveLetter.empty()) {
            volumeIndex = matchPreparedVolume(volumes, QString::fromStdString(resolved->second.driveLetter));
            if (target) pattern = QString::fromStdString(target->volume) + target->relativePath;
          }
        }
        if (command.kind != UwfmgrKind::FileAddExclusion || !volumeIndex) continue;
        const auto& volume = volumes[*volumeIndex];
        if (!volume.supportsFileOperations || !volume.conflictIndex || volume.conflictIndex->empty()) continue;
        const QString absolutePath = preparedAbsoluteFilePath(volume, pattern);
        auto& cache = prepared.volumeConflicts[*volumeIndex];
        if (cache.contains(absolutePath)) continue;
        auto conflict = volume.conflictIndex->conflictingStagedPath(absolutePath, stop);
        if (stop.stop_requested()) return PreparedImport{[] { return std::nullopt; }};
        cache.emplace(absolutePath, std::move(conflict));
      }
    }
    if (stop.stop_requested()) return PreparedImport{[] { return std::nullopt; }};

    return PreparedImport{
        [owner, revision, topology, rootRequired, sessionEditingAllowed, commands, prepared = std::move(prepared)]() -> std::optional<ImportReport> {
          const auto live = owner.lock();
          if (!live || !live->active || live->registryEditor->fileStagingRegistryRootRequired() != rootRequired || !live->owner ||
              live->volumeGeneration != topology || live->editRevision != revision ||
              (live->editingAllowed && !live->resetting && !live->pendingRebase) != sessionEditingAllowed)
            return std::nullopt;
          return ConfigurationImporter::apply(*live->owner, live, commands, prepared);
        }};
  };
}

ImportReport ConfigurationImporter::apply(ConfigurationEditSession& session, const std::shared_ptr<ConfigurationEditSession::State>& state,
                                          const QList<UwfmgrCommand>& commands, const PreparedBatch& prepared) {
  const auto editors = state->editors();
  const auto beforeFilter = state->global->draft.filterEnabled;
  const auto beforeOverlay = state->global->draft.overlay;
  const bool beforeDiskStorage = state->maintenance->draft().storageVolume.has_value();
  const auto beforeOverlayPending = state->globalEditor->pendingOverlay();
  const auto beforeRegistry = ExclusionChangeSnapshot::capture(state->global->registry);
  const auto beforePolicyIntent = state->policy->intent();
  const auto beforeMaintenance = state->maintenance->draft();
  struct VolumeBefore {
    VolumeConfigurationDraft status;
    ExclusionChangeSnapshot files;
  };
  std::vector<VolumeBefore> beforeVolumes;
  beforeVolumes.reserve(editors.size());
  for (const auto& editor : editors) beforeVolumes.push_back({editor->status()->draft(), ExclusionChangeSnapshot::capture(editor->files()->draft())});

  ConfigurationEditSession::Publication update(state);
  std::vector<FileStagingConflictPolicy::ScopedPrecheckCache> conflictCaches;
  if (prepared.volumeConflicts.size() == editors.size()) {
    conflictCaches.reserve(editors.size());
    for (std::size_t i = 0; i < editors.size(); ++i)
      if (!prepared.volumeConflicts[i].empty()) conflictCaches.emplace_back(editors[i]->fileConflicts(), &prepared.volumeConflicts[i]);
  }
  auto rows = evaluate(state, commands, prepared);
  conflictCaches.clear();
  update.resume();

  const bool globalDraftChanged = state->global->draft.filterEnabled != beforeFilter || state->global->draft.overlay != beforeOverlay;
  const bool diskStorageChanged = state->maintenance->draft().storageVolume.has_value() != beforeDiskStorage;
  const bool overlayPendingChanged = state->globalEditor->pendingOverlay() != beforeOverlayPending;
  const bool registryChanged = beforeRegistry.differs(state->global->registry);
  const bool policyChanged = state->policy->intent() != beforePolicyIntent;
  const bool maintenanceChanged = state->maintenance->draft() != beforeMaintenance;
  bool changed = globalDraftChanged || registryChanged || policyChanged || maintenanceChanged;
  struct VolumeDelta {
    bool status = false;
    bool files = false;
  };
  std::vector<VolumeDelta> volumeDeltas(editors.size());
  for (std::size_t i = 0; i < editors.size(); ++i) {
    volumeDeltas[i].status = editors[i]->status()->draft() != beforeVolumes[i].status;
    volumeDeltas[i].files = beforeVolumes[i].files.differs(editors[i]->files()->draft());
    changed |= volumeDeltas[i].status || volumeDeltas[i].files;
  }

  if (changed) {
    const auto current = [&] {
      return state->active && state->volumeGeneration == update.volumeGeneration && state->observationGeneration == update.observationGeneration;
    };
    // Child signals remain observable after all edits are applied. Coalesce
    // their forwarding to the session into a single notification of the complete draft.
    EditorSignalScope<ConfigurationEditSession> pending(session);
    for (std::size_t i = 0; i < editors.size() && current(); ++i)
      if (volumeDeltas[i].status || volumeDeltas[i].files) (void)update.volumeUpdates[i].publishDraft(volumeDeltas[i].status, volumeDeltas[i].files, current);
    if (registryChanged && current()) {
      emit update.registry->stateChanged();
      if (current()) emit update.registry->pendingChanged();
    }
    if (maintenanceChanged) (void)update.maintenanceUpdate.publishSnapshot(current);
    if (globalDraftChanged) {
      (void)update.globalUpdate.publishSnapshot(current);
      if (current()) emit update.global->pendingChanged();
    } else if (diskStorageChanged && current()) {
      emit update.global->stateChanged();
    }
    if (policyChanged) {
      (void)update.policyUpdate.publishSnapshot(current);
    } else if (overlayPendingChanged && current()) {
      emit update.policy->stateChanged();
    }
    pending.resume();
    if (state->owner) emit state->owner->pendingChanged();
  }
  return ImportReport(std::move(rows));
}

QList<ImportResult> ConfigurationEditSession::importCommands(const QList<UwfmgrCommand>& commands) {
  auto prepared = prepareImport()(commands, {});
  if (auto report = prepared()) return std::move(report->rows);
  QList<ImportResult> rejected;
  for (const auto& command : commands)
    if (command.parseError != ParseError::Comment)
      rejected.append({ImportResult::Status::Failed, command.sourceLineNo, QString::fromStdString(command.rawLine),
                       ApplicationText::tr("The configuration changed. Review the latest values and try again.")});
  return rejected;
}

}  // namespace uwf::app
