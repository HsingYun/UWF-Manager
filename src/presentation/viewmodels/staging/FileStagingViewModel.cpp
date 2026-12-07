// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/staging/FileStagingViewModel.h"

#include <QPointer>
#include <algorithm>
#include <set>
#include <utility>

#include "application/identity/contracts/ObjectIdentity.h"
#include "application/paths/PathPolicy.h"
#include "application/staging/editing/FileStagingEntries.h"
#include "domain/uwf/policies/VolumePolicy.h"
#include "foundation/paths/DriveLetter.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/viewmodels/common/AutomaticCommitText.h"
#include "presentation/viewmodels/common/PresentationText.h"
#include "presentation/viewmodels/common/RuntimeWriteText.h"

namespace uwf::presentation {

FileStagingViewModel::FileStagingViewModel(std::shared_ptr<app::FileStagingEditing> editing) : m_editing(std::move(editing)) {
  rebuildEntries();
  connect(m_editing.get(), &app::FileStagingEditing::entriesChanged, this, &FileStagingViewModel::rebuildEntries);
  connect(m_editing.get(), &app::FileStagingEditing::storageUnavailable, this, &FileStagingViewModel::storageUnavailable);
  connect(m_editing.get(), &app::FileStagingEditing::storageAvailabilityChanged, this, [this] {
    const QPointer self(this);
    emit storageAvailabilityChanged();
    if (self) emit modificationAvailabilityChanged();
    if (self) emit commitAvailabilityChanged();
  });
  connect(m_editing.get(), &app::FileStagingEditing::pathRejected, this, &FileStagingViewModel::reportRejection);
  connect(m_editing.get(), &app::FileStagingEditing::busyChanged, this, [this] {
    const QPointer self(this);
    emit modificationAvailabilityChanged();
    if (self) emit commitAvailabilityChanged();
  });
  connect(m_editing.get(), &app::FileStagingEditing::updateFailed, this, [this](const QString& error) {
    emit warningRaised(PresentationText::tr("File staging could not be saved"),
                       PresentationText::tr("The file staging state was reloaded after the update could not be completed:\n%1").arg(error));
  });
}

FileStagingViewModel::~FileStagingViewModel() {
  disconnect(m_editing.get(), nullptr, this, nullptr);
  m_preparation.cancel();
  if (m_cancelPreparation) m_cancelPreparation();
}

void FileStagingViewModel::runPreparation(const std::function<app::FileStagingPreparation()>& create) {
  const QPointer self(this);
  auto preparation = create();
  if (!self) {
    if (preparation.cancel) preparation.cancel();
    return;
  }
  if (!preparation.complete) return;
  if (!preparation.prepare) {
    preparation.complete({});
    return;
  }
  m_preparation.cancel();
  if (auto previousCancel = std::exchange(m_cancelPreparation, {})) previousCancel();
  if (!self) {
    if (preparation.cancel) preparation.cancel();
    return;
  }
  m_cancelPreparation = std::move(preparation.cancel);
  m_preparation.start(
      [prepare = std::move(preparation.prepare)](const std::stop_token stop) {
        prepare(stop);
        return std::monostate{};
      },
      [this, complete = std::move(preparation.complete)](AsyncResult<std::monostate> result) {
        m_cancelPreparation = {};
        const auto* failure = std::get_if<std::exception_ptr>(&result);
        complete(failure ? *failure : std::exception_ptr{});
      });
}

void FileStagingViewModel::rebuildEntries() {
  const auto editing = m_editing;
  m_rebuildGate.run(this, [this, editing] {
    const QPointer self(this);
    auto entries = editing->entries();
    if (!self) return;
    const auto baseline = editing->baselineEntries();
    if (!self) return;
    const app::FileStagingChanges changes{baseline, entries};
    const auto additions = changes.added();
    std::set<app::FileStagingEntryKey> added;
    for (const auto& entry : additions) added.insert(app::fileStagingEntryKey(entry));
    QList<Row> rows;
    for (auto removed = changes.removed(); const auto& entry : std::as_const(removed)) rows.append({entry, ItemStatus::Removed});
    for (const auto& entry : std::as_const(entries))
      rows.append({entry, added.contains(app::fileStagingEntryKey(entry)) ? ItemStatus::Added : ItemStatus::Normal});
    beginResetModel();
    if (!self) return;
    const auto previousAutomaticCommit = automaticCommitSummary();
    m_entries = std::move(entries);
    m_rows = std::move(rows);
    endResetModel();
    if (!self) return;
    if (previousAutomaticCommit != automaticCommitSummary()) emit automaticCommitStateChanged();
    if (!self) return;
    emit entriesChanged();
  });
}
const FileStagingViewModel::Row* FileStagingViewModel::rowForIndex(const QModelIndex& index) const {
  if (!index.isValid() || index.model() != this || index.column() != 0 || index.row() < 0 || index.row() >= m_rows.size()) return nullptr;
  return &m_rows[index.row()];
}
int FileStagingViewModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : static_cast<int>(m_rows.size()); }
QVariant FileStagingViewModel::data(const QModelIndex& index, int role) const {
  const auto* row = rowForIndex(index);
  if (!row) return {};
  const auto& entry = row->entry;
  const bool directory = entry.kind == app::FileStagingKind::Directory;
  if (role == Qt::DisplayRole || role == PathRole) return entry.path;
  if (role == DirectoryRole) return directory;
  if (role == StatusRole) return static_cast<int>(row->status);
  if (role == StatusTextRole)
    return row->status == ItemStatus::Removed ? PresentationText::tr("Pending removal")
           : row->status == ItemStatus::Added ? PresentationText::tr("Added")
                                              : automaticCommitPresentation(entry).status;
  if (role == BadgeRole)
    return static_cast<int>(row->status == ItemStatus::Removed ? ItemBadge::Remove : row->status == ItemStatus::Added ? ItemBadge::Add : ItemBadge::None);
  if (role == IconResourceRole) return directory ? QStringLiteral(":/icons/folder.svg") : QStringLiteral(":/icons/file.svg");
  if (role == Qt::ToolTipRole)
    return (directory ? PresentationText::tr("Folder: %1") : PresentationText::tr("File: %1")).arg(entry.path) + '\n' +
           automaticCommitPresentation(entry).description;
  return {};
}
FileStagingViewModel::CommitDecision FileStagingViewModel::commitDecision(const QModelIndex& index) const {
  const auto* row = rowForIndex(index);
  if (!row) return {};
  const auto& entry = row->entry;
  if (entry.kind != app::FileStagingKind::File && entry.kind != app::FileStagingKind::Directory) return {};
  const bool directory = entry.kind == app::FileStagingKind::Directory;
  if (!app::isAbsoluteLocalFileStagingPath(entry.path) || app::paths::isDriveRoot(entry.path)) return {};
  std::optional<app::paths::VolumeFilePath> target;
  if (entry.fileTarget) {
    target = app::paths::resolveVolumeFilePath(entry.fileTarget->relativePath, {}, entry.fileTarget->volumeId);
    if (target && !app::paths::parseLocalFilePath(app::paths::volumeFilePath(*target))) target.reset();
    if (target && app::paths::stripTrailingSeparators(target->relativePath.toStdString()).empty()) return {};
  }
  if (!storageAvailable()) {
    return {true, false, directory, {}, {}, PresentationText::tr("File staging is unavailable: %1").arg(storageError())};
  }
  if (busy()) {
    return {true, false, directory, {}, {}, PresentationText::tr("Please wait for the operation to finish.")};
  }
  const auto& commit = m_availability.commit;
  if (!target) {
    QString restriction = commit.unresolvedTargetRestriction;
    if (restriction.isEmpty()) {
      restriction = !commit.globalRestriction.isEmpty()
                        ? commit.globalRestriction
                        : (!commit.volumes && !commit.page.allowed
                               ? (commit.page.restriction.isEmpty() ? PresentationText::tr("UWF is currently unavailable") : commit.page.restriction)
                               : PresentationText::tr("The volume's current protection state could not be confirmed. Refresh before committing changes."));
    }
    return {true, false, directory, {}, {}, std::move(restriction)};
  }
  VolumeCommitState effectiveState = commit.page;
  if (commit.volumes) {
    if (const auto found = commit.volumes->find(target->volume); found != commit.volumes->end()) {
      effectiveState = found->second;
    } else {
      effectiveState = {};
      effectiveState.allowed = false;
      effectiveState.restriction =
          !commit.unknownVolumeRestriction.isEmpty()
              ? commit.unknownVolumeRestriction
              : (!commit.globalRestriction.isEmpty() ? commit.globalRestriction : PresentationText::tr("UWF is currently unavailable"));
    }
  } else if (effectiveState.driveLetter.isEmpty()) {
    if (const auto split = app::paths::splitVolumeFilePath(entry.path); split && app::equalObjectNames(split->relativePath, target->relativePath)) {
      if (const auto letter = drive::normalize(split->volume); !letter.empty()) effectiveState.driveLetter = QString::fromStdString(letter);
    }
  }
  const auto evaluated = evaluateVolumeFileCommit(effectiveState, *target);
  return {true, evaluated.allowed, directory, evaluated.targetPath, evaluated.fileTarget, evaluated.restriction};
}
bool FileStagingViewModel::canCommit(const QModelIndex& index) const { return commitDecision(index).allowed; }
QString FileStagingViewModel::commitRestriction(const QModelIndex& index) const { return commitDecision(index).restriction; }
void FileStagingViewModel::requestCommit(const QModelIndex& index) {
  if (const auto decision = commitDecision(index); decision.allowed && !decision.targetPath.isEmpty())
    emit commitFileRequested(decision.targetPath, decision.fileTarget, decision.directory ? app::CommitTargetKind::Folder : app::CommitTargetKind::File);
}
void FileStagingViewModel::load() {
  const auto editing = m_editing;
  runPreparation([editing] { return editing->prepareLoad(); });
}
void FileStagingViewModel::retranslate() {
  if (rowCount() > 0) emit dataChanged(index(0), index(rowCount() - 1), {Qt::ToolTipRole, StatusTextRole});
}
QString FileStagingViewModel::summaryText() const {
  const auto directories = std::ranges::count_if(m_entries, [](const auto& entry) { return entry.kind == app::FileStagingKind::Directory; });
  const auto summary =
      PresentationText::tr("%1 staged entries · %2 files · %3 folders").arg(m_entries.size()).arg(m_entries.size() - directories).arg(directories);
  return summary + QStringLiteral(" · ") + (busy() ? PresentationText::tr("Please wait for the operation to finish.") : automaticCommitPresentation().status);
}

FileStagingViewModel::ControlsPresentation FileStagingViewModel::controlsPresentation(const bool hasSelection, const bool removedSelection) const {
  ControlsPresentation view;
  view.available = storageAvailable();
  const bool isWritable = writable();
  view.canAdd = canAddEntries();
  view.restore = removedSelection;
  view.canRemove = (view.restore ? view.canAdd : isWritable) && hasSelection;
  const auto unavailable = PresentationText::tr("File staging is unavailable: %1").arg(storageError());
  const auto readonlyReason = busy()                                                       ? PresentationText::tr("Please wait for the operation to finish.")
                              : editingRestriction() == app::RuntimeWriteRestriction::None ? PresentationText::tr("Read-only")
                                                                                           : editingRestrictionText();
  view.summary = view.available ? summaryText() : unavailable;
  const auto additionRestriction = !view.available ? unavailable : readonlyReason;
  view.addToolTip = view.canAdd ? PresentationText::tr("Add files or a folder to the automatic commit list.") : additionRestriction;
  view.addFileToolTip =
      view.canAdd ? PresentationText::tr("Select one or more files to commit automatically before safe shutdown or restart.") : additionRestriction;
  view.addDirectoryToolTip =
      view.canAdd ? PresentationText::tr("Select a folder whose files will be committed recursively before safe shutdown or restart.") : additionRestriction;
  view.removeLabel = view.restore ? PresentationText::tr("Undo removal") : PresentationText::tr("Remove selected");
  view.removeToolTip = !view.available                                 ? unavailable
                       : !isWritable || (view.restore && !view.canAdd) ? readonlyReason
                       : !hasSelection                                 ? PresentationText::tr("Select entries to remove.")
                       : view.restore                                  ? PresentationText::tr("Undo removal")
                                                                       : PresentationText::tr("Mark selected paths for removal. Takes effect after Apply.");
  return view;
}

QString FileStagingViewModel::editingRestrictionText() const { return runtimeWriteRestrictionText(editingRestriction()); }

AutomaticCommitPresentation FileStagingViewModel::automaticCommitPresentation() const {
  return uwf::presentation::automaticCommitPresentation(automaticCommitSummary(), {}, m_availability.enhancedModeAvailable);
}

app::AutomaticCommitDisposition FileStagingViewModel::automaticCommitDisposition(const app::FileStagingEntry& entry) const {
  if (!entry.fileTarget) return app::AutomaticCommitDisposition::Unavailable;
  const auto& volumes = *m_availability.automaticCommitVolumes;
  const auto found = volumes.dispositions.find(core::volumeIdentity(entry.fileTarget->volumeId));
  return found != volumes.dispositions.end() ? found->second : volumes.unregistered;
}

app::AutomaticCommitSummary FileStagingViewModel::automaticCommitSummary() const {
  if (!m_availability.automaticCommitVolumes || m_entries.isEmpty()) return m_availability.automaticCommit;
  app::AutomaticCommitSummary summary;
  for (const auto& entry : m_entries) summary.include(automaticCommitDisposition(entry));
  return summary;
}

AutomaticCommitPresentation FileStagingViewModel::automaticCommitPresentation(const app::FileStagingEntry& entry) const {
  if (!m_availability.automaticCommitVolumes)
    return uwf::presentation::automaticCommitPresentation(m_availability.automaticCommit, {}, m_availability.enhancedModeAvailable);
  app::AutomaticCommitSummary summary;
  summary.include(automaticCommitDisposition(entry));
  return uwf::presentation::automaticCommitPresentation(summary, {}, m_availability.enhancedModeAvailable);
}

void FileStagingViewModel::setAvailability(const Availability availability) {
  if (m_availability == availability) return;
  const auto previousPresentation = automaticCommitPresentation();
  const auto previous = std::exchange(m_availability, availability);
  const bool restrictionChanged = previous.editingRestriction != availability.editingRestriction;
  const bool enhancedChanged = previous.enhancedModeAvailable != availability.enhancedModeAvailable;
  const bool commitChanged = previous.commit != availability.commit;
  const bool summaryChanged =
      previous.automaticCommit != availability.automaticCommit || previous.automaticCommitVolumes != availability.automaticCommitVolumes;
  const bool aggregatePresentationChanged = summaryChanged || (enhancedChanged && previousPresentation != automaticCommitPresentation());
  const auto hasEligibleRow = [&] {
    if (!m_availability.automaticCommitVolumes) return false;
    for (const auto& entry : std::as_const(m_entries))
      if (automaticCommitDisposition(entry) == app::AutomaticCommitDisposition::CheckDurability) return true;
    return false;
  };
  const bool rowsPresentationChanged = aggregatePresentationChanged || (enhancedChanged && hasEligibleRow());
  const QPointer self(this);
  if (rowsPresentationChanged && rowCount() > 0) emit dataChanged(index(0), index(rowCount() - 1), {Qt::ToolTipRole, StatusTextRole});
  if (!self) return;
  if (aggregatePresentationChanged) emit automaticCommitStateChanged();
  if (!self) return;
  if (restrictionChanged || previous.readOnly != availability.readOnly || previous.additionsAllowed != availability.additionsAllowed)
    emit modificationAvailabilityChanged();
  if (self && enhancedChanged) emit enhancedModeAvailabilityChanged();
  if (self && commitChanged) emit commitAvailabilityChanged();
}

void FileStagingViewModel::addEntries(const QList<app::FileStagingEntry>& entries) {
  const auto editing = m_editing;
  if (canAddEntries()) runPreparation([editing, entries] { return editing->prepareAddEntries(entries); });
}

void FileStagingViewModel::removePaths(const QStringList& paths) {
  const auto editing = m_editing;
  if (writable() && !paths.isEmpty()) runPreparation([editing, paths] { return editing->prepareRemovePaths(paths); });
}
void FileStagingViewModel::restorePaths(const QStringList& paths) {
  const auto editing = m_editing;
  if (canAddEntries() && !paths.isEmpty()) runPreparation([editing, paths] { return editing->prepareRestorePaths(paths); });
}

void FileStagingViewModel::reportRejection(const app::FileStagingRejection& rejection) {
  using Kind = app::FileStagingRejection::Kind;
  const auto& detail = rejection.detail;
  QString body;
  switch (rejection.kind) {
    case Kind::NonLocalPath:
      body = PresentationText::tr("Only absolute paths on local volumes can be added to automatic file staging:\n%1").arg(detail);
      break;
    case Kind::InspectionFailed:
      body = PresentationText::tr("The selected path could not be inspected:\n%1").arg(detail);
      break;
    case Kind::ReparsePoint:
      body = PresentationText::tr("Reparse points cannot be added to automatic file staging:\n%1").arg(detail);
      break;
    case Kind::WrongType:
      body = PresentationText::tr("The selected path does not exist or is not the expected file type:\n%1").arg(detail);
      break;
    case Kind::MissingDrive:
      body = PresentationText::tr("The path has no drive letter and cannot be added to file staging:\n%1").arg(detail);
      break;
    case Kind::WrongDrive:
      body = PresentationText::tr("The selected path is on volume %1. Add it from that volume's File staging tab.").arg(detail);
      break;
    case Kind::ResolutionFailed:
      body = PresentationText::tr("Failed to resolve the target volume: %1").arg(detail);
      break;
    case Kind::DriveRoot:
      body = PresentationText::tr("A volume root cannot be staged because it would recursively commit the entire volume.");
      break;
    case Kind::ExclusionConflict:
      body = PresentationText::tr("This path overlaps a UWF file exclusion. Remove the exclusion before adding the staged path:\n%1").arg(detail);
      break;
  }
  emit warningRaised(PresentationText::tr("Cannot stage this path"), body);
}

}  // namespace uwf::presentation

#include "moc_FileStagingViewModel.cpp"
