// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/configuration/ExclusionListViewModel.h"

#include <QHash>
#include <QPointer>
#include <algorithm>
#include <tuple>
#include <utility>

#include "application/identity/contracts/ObjectIdentity.h"
#include "application/paths/ExclusionCoverage.h"
#include "application/paths/PathPolicy.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/viewmodels/common/PresentationText.h"

namespace uwf::presentation {
namespace {
QString normalizeManualFileInput(const QString& rawInput) {
  if (rawInput.size() > 2 && rawInput.front() == u'"' && rawInput.back() == u'"') return rawInput.sliced(1, rawInput.size() - 2);
  return rawInput;
}

QString findExistingExactEntry(const app::ExclusionDraft& draft, const QString& path) {
  const QString key = draft.identityKey(path);
  for (const auto& entry : draft.added())
    if (draft.identityKey(entry) == key) return entry;
  for (const auto& entry : draft.next())
    if (!draft.isRemoved(entry) && draft.identityKey(entry) == key) return entry;
  return path;
}

std::optional<QString> findEquivalentRegistryEntry(const app::ExclusionDraft& draft, const QString& expandedTarget, const bool removedOnly) {
  if (removedOnly) {
    for (const auto& entry : draft.removed())
      if (app::equalObjectNames(app::paths::expandRegistryHive(entry), expandedTarget)) return entry;
    return std::nullopt;
  }
  for (const auto& entry : draft.added())
    if (app::equalObjectNames(app::paths::expandRegistryHive(entry), expandedTarget)) return entry;
  for (const auto& entry : draft.next())
    if (!draft.isRemoved(entry) && app::equalObjectNames(app::paths::expandRegistryHive(entry), expandedTarget)) return entry;
  return std::nullopt;
}

QString rejectionMessage(const app::ExclusionEditor::EditResult& result, const QString& volumeLabel) {
  switch (result.outcome) {
    case app::ExclusionImportOutcome::RejectedNotOnVolume:
      return volumeLabel.isEmpty()
                 ? PresentationText::tr("Enter a path on this volume.")
                 : PresentationText::tr("The selected path %1 is not on volume %2, and therefore cannot be added as an exclusion for this volume.")
                       .arg(result.path, volumeLabel);
    case app::ExclusionImportOutcome::RejectedMissingVolume:
    case app::ExclusionImportOutcome::RejectedReadOnly:
    case app::ExclusionImportOutcome::RejectedForbidden:
      return result.reason;
    case app::ExclusionImportOutcome::RejectedConflict:
      return PresentationText::tr("This path overlaps a file staging entry. Remove the staged path before adding the exclusion:\n%1").arg(result.conflict);
    default:
      return {};
  }
}

struct PreparedManualPath {
  QString input;
  std::optional<QString> existingEquivalent;
};

PreparedManualPath prepareManualPath(const app::ExclusionEditor& editor, const QString& rawInput) {
  if (editor.kind() == app::ExclusionEditor::Kind::File) return {.input = normalizeManualFileInput(rawInput), .existingEquivalent = std::nullopt};
  const QString expanded = app::paths::expandRegistryHive(rawInput);
  if (const auto existing = findEquivalentRegistryEntry(editor.draft(), expanded, false)) return {.input = expanded, .existingEquivalent = *existing};
  if (const auto removed = findEquivalentRegistryEntry(editor.draft(), expanded, true)) return {.input = *removed, .existingEquivalent = std::nullopt};
  return {.input = expanded, .existingEquivalent = std::nullopt};
}
}  // namespace
ExclusionListViewModel::ExclusionListViewModel(std::shared_ptr<app::ExclusionEditor> editor, QObject* parent)
    : QAbstractListModel(parent), m_editor(std::move(editor)) {
  m_metadataTimer.setSingleShot(true);
  connect(&m_metadataTimer, &QTimer::timeout, this, &ExclusionListViewModel::readFileMetadata);
  connect(m_editor.get(), &app::ExclusionEditor::baselineChanged, this, &ExclusionListViewModel::invalidateFileMetadata);
  connect(m_editor.get(), &app::ExclusionEditor::stateChanged, this, &ExclusionListViewModel::rebuildRows);
  connect(m_editor.get(), &app::ExclusionEditor::editingAvailabilityChanged, this, &ExclusionListViewModel::editingAvailabilityChanged);
  connect(m_editor.get(), &app::ExclusionEditor::removalAvailabilityChanged, this, [this] {
    if (!m_rows.isEmpty()) emit dataChanged(index(0), index(rowCount() - 1), {Qt::ToolTipRole, StatusTextRole, RequiredRole});
    emit removalAvailabilityChanged();
  });
  rebuildRows();
}

QString ExclusionListViewModel::additionHint() const {
  if (readOnly()) return PresentationText::tr("Read-only");
  if (const auto reason = additionDisabledReason(); !reason.isEmpty()) return reason;
  return kind() == Kind::File ? PresentationText::tr("Add a file or folder to the exclusion list.")
                              : PresentationText::tr("Add a registry key to the exclusion list, or enable a persistence switch.");
}

ExclusionListViewModel::FileCommitState ExclusionListViewModel::fileCommitState(const QString& relativePath) const {
  FileCommitState state;
  if (kind() != Kind::File) return state;
  const auto path = absoluteFilePath(relativePath);
  const auto found = m_fileKinds.constFind(path);
  const auto observed = found == m_fileKinds.cend() ? std::nullopt : found.value();
  state.kind = observed.value_or(app::ExclusionEditor::fileEntryKindHint(path));
  const bool admitted = m_editor->canCommitFile(relativePath);
  state.visible = !m_commitRestriction.isEmpty() || (admitted && (found == m_fileKinds.cend() || observed.has_value()));
  state.enabled = admitted && observed.has_value();
  return state;
}
QString ExclusionListViewModel::restorationRestriction(const QVector<Selection>& selection) const {
  const auto result = m_editor->restorationResult(selection);
  if (result.outcome == ImportOutcome::Applied) return {};
  if (result.outcome == ImportOutcome::RejectedConflict)
    return PresentationText::tr("This path overlaps a file staging entry. Remove the staged path before adding the exclusion:\n%1").arg(result.conflict);
  return result.reason.isEmpty() ? PresentationText::tr("Selected entries cannot currently be restored.") : result.reason;
}
ExclusionListViewModel::RemovalAction ExclusionListViewModel::removalAction(const QModelIndexList& indexes, const QVector<Selection>& selection) const {
  if (!isRemovedSelection(indexes)) return RemovalAction::Remove;
  const auto isDraftRemoval = [this](const Selection& item) {
    if (item.persistence) {
      const auto& flag = *item.persistence == PersistenceItem::DomainSecretKey ? draft().domainSecretKey : draft().tscal;
      return flag.pendingNext == false;
    }
    return draft().isRemoved(kind() == Kind::File ? absoluteFilePath(item.path) : item.path);
  };
  return !selection.isEmpty() && std::ranges::all_of(selection, isDraftRemoval) ? RemovalAction::UndoRemoval : RemovalAction::RestoreNextSession;
}

QString ExclusionListViewModel::volumeDisplayLabel() const {
  if (!driveLetter().isEmpty()) return driveLetter();
  if (!m_editor->fileVolumeId().empty()) return QStringLiteral("Volume{") + QString::fromStdString(m_editor->fileVolumeId()) + u'}';
  return {};
}

ExclusionListViewModel::ManualPathValidation ExclusionListViewModel::validateManualPath(const QString& rawInput) const {
  if (rawInput.isEmpty()) return {};
  const auto prepared = prepareManualPath(*m_editor, rawInput);
  const auto preview = m_editor->previewSelectedPath(prepared.input);
  switch (preview.outcome) {
    case app::ExclusionImportOutcome::Applied: {
      if (prepared.existingEquivalent) {
        return {ManualPathValidation::State::Invalid, *prepared.existingEquivalent,
                PresentationText::tr("Already in the exclusion list: %1").arg(*prepared.existingEquivalent)};
      }
      if (kind() == Kind::File) {
        const auto address = m_editor->draft().fileAddress(preview.path);
        if (address && address->relativePath.size() > 1 && address->relativePath.endsWith(u'\\')) {
          return {ManualPathValidation::State::Warning, preview.path,
                  PresentationText::tr("Paths ending with a backslash do not exclude files inside the folder. Remove the trailing backslash to exclude the "
                                       "folder and its contents.")};
        }
      } else if (preview.path.endsWith(u'\\')) {
        return {ManualPathValidation::State::Warning, preview.path,
                PresentationText::tr("Keys ending with a backslash do not exclude subkeys or values inside the key. Remove the trailing backslash to exclude "
                                     "the key and its subkeys.")};
      }
      return {ManualPathValidation::State::Valid, preview.path, {}};
    }
    case app::ExclusionImportOutcome::NoOp: {
      const QString existing = findExistingExactEntry(m_editor->draft(), preview.path.isEmpty() ? prepared.input : preview.path);
      return {ManualPathValidation::State::Invalid, existing, PresentationText::tr("Already in the exclusion list: %1").arg(existing)};
    }
    case app::ExclusionImportOutcome::RejectedNotOnVolume:
    case app::ExclusionImportOutcome::RejectedMissingVolume:
    case app::ExclusionImportOutcome::RejectedReadOnly:
    case app::ExclusionImportOutcome::RejectedForbidden:
    case app::ExclusionImportOutcome::RejectedConflict:
      return {ManualPathValidation::State::Invalid, preview.path, rejectionMessage(preview, volumeDisplayLabel())};
    default:
      return {};
  }
}

ExclusionListViewModel::AddPathsResult ExclusionListViewModel::addManualPath(const QString& rawInput) {
  if (rawInput.isEmpty()) return {};
  const auto prepared = prepareManualPath(*m_editor, rawInput);
  if (prepared.existingEquivalent) {
    const auto preview = m_editor->previewSelectedPath(prepared.input);
    if (preview.outcome == app::ExclusionImportOutcome::Applied) {
      AddPathsResult summary;
      summary.duplicateTarget = *prepared.existingEquivalent;
      summary.duplicateDetail = PresentationText::tr("Already in the exclusion list: %1").arg(*prepared.existingEquivalent);
      return summary;
    }
  }
  return addSelectedPaths({prepared.input});
}

ExclusionListViewModel::AddPathsResult ExclusionListViewModel::addSelectedPaths(const QStringList& paths) {
  AddPathsResult summary;
  const auto editor = m_editor;
  const QString volumeLabel = volumeDisplayLabel();
  QStringList warnings;
  QStringList duplicates;
  bool onlyVolumeMismatches = true;
  {
    const auto batch = editor->beginBatch();
    for (const auto& path : paths) {
      const auto result = editor->addSelectedPath(path);
      switch (result.outcome) {
        case app::ExclusionImportOutcome::Applied:
          summary.addedAny = true;
          break;
        case app::ExclusionImportOutcome::NoOp: {
          const QString existing = result.path.isEmpty() ? path : findExistingExactEntry(editor->draft(), result.path);
          if (!existing.isEmpty()) duplicates.append(existing);
          break;
        }
        case app::ExclusionImportOutcome::RejectedNotOnVolume:
          warnings.append(rejectionMessage(result, volumeLabel));
          break;
        case app::ExclusionImportOutcome::RejectedMissingVolume:
        case app::ExclusionImportOutcome::RejectedReadOnly:
        case app::ExclusionImportOutcome::RejectedForbidden:
        case app::ExclusionImportOutcome::RejectedConflict:
          onlyVolumeMismatches = false;
          warnings.append(rejectionMessage(result, volumeLabel));
          break;
        default:
          break;
      }
    }
  }
  if (!warnings.isEmpty()) {
    summary.warningTitle = onlyVolumeMismatches ? PresentationText::tr("Path is not on this volume") : PresentationText::tr("Cannot add this exclusion");
    summary.warningBody = warnings.join(QStringLiteral("\n\n"));
    return summary;
  }
  if (!summary.addedAny && !duplicates.isEmpty()) {
    if (duplicates.size() == 1) summary.duplicateTarget = duplicates.front();
    summary.duplicateDetail = duplicates.size() == 1
                                  ? PresentationText::tr("Already in the exclusion list: %1").arg(duplicates.front())
                                  : PresentationText::tr("%n item(s) are already in the exclusion list.", nullptr, static_cast<int>(duplicates.size()));
  }
  return summary;
}

ExclusionListViewModel::RemovalPresentation ExclusionListViewModel::removalPresentation(const QModelIndexList& indexes,
                                                                                        const QVector<Selection>& selection) const {
  RemovalPresentation view;
  const auto action = removalAction(indexes, selection);
  view.restore = action != RemovalAction::Remove;
  const bool hasSelection = !indexes.isEmpty();
  const bool locked = readOnly();
  const QString restoreRestriction = (hasSelection && !locked && view.restore) ? restorationRestriction(selection) : QString{};
  auto removeRestriction = app::ExclusionEditor::RemovalRestriction::None;
  if (hasSelection && !locked && !view.restore) {
    QStringList paths;
    paths.reserve(selection.size());
    for (const auto& item : selection) paths.append(kind() == Kind::File ? absoluteFilePath(item.path) : item.path);
    removeRestriction = m_editor->removalRestriction(paths);
  }
  view.enabled = hasSelection && !locked && (view.restore ? restoreRestriction.isEmpty() : removeRestriction == app::ExclusionEditor::RemovalRestriction::None);
  view.label = action == RemovalAction::UndoRemoval          ? PresentationText::tr("Undo removal")
               : action == RemovalAction::RestoreNextSession ? PresentationText::tr("Restore for next session")
                                                             : PresentationText::tr("Remove selected");
  if (locked)
    view.toolTip = PresentationText::tr("Read-only");
  else if (!hasSelection)
    view.toolTip = PresentationText::tr("Select entries to remove.");
  else if (view.restore && !view.enabled)
    view.toolTip = restoreRestriction;
  else if (!view.enabled)
    view.toolTip = removeRestriction == app::ExclusionEditor::RemovalRestriction::ReadOnly ? PresentationText::tr("Read-only")
                   : removeRestriction == app::ExclusionEditor::RemovalRestriction::UnknownNextBaseline
                       ? PresentationText::tr("The volume's next-session configuration could not be confirmed. Refresh before removing exclusions.")
                       : PresentationText::tr(
                             "This registry exclusion is required while File staging contains saved entries. Clear the File staging list before removing it.");
  else
    view.toolTip = view.restore ? view.label : PresentationText::tr("Remove the selected entries from the exclusion list. Takes effect after Apply.");
  return view;
}

int ExclusionListViewModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : static_cast<int>(m_rows.size()); }

QVariant ExclusionListViewModel::data(const QModelIndex& index, const int role) const {
  if (!index.isValid() || index.model() != this || index.column() != 0 || index.row() < 0 || index.row() >= m_rows.size()) return {};
  const auto& row = m_rows.at(index.row());
  switch (role) {
    case Qt::DisplayRole:
      return row.persistence ? (*row.persistence == PersistenceItem::DomainSecretKey ? PresentationText::tr("Domain Secret Key persistence")
                                                                                     : PresentationText::tr("Terminal Services license persistence"))
                             : row.path;
    case PathRole:
      return row.path;
    case Qt::ToolTipRole:
      return rowToolTip(row);
    case IconResourceRole:
      return row.icon;
    case StatusRole:
      return static_cast<int>(row.status);
    case StatusTextRole: {
      const bool required = kind() == Kind::Registry && app::isFileStagingRegistryRoot(row.path) && m_editor->fileStagingRegistryRootRequired();
      return row.status == ItemStatus::Removed                                 ? PresentationText::tr("Pending removal")
             : row.status == ItemStatus::Added                                 ? PresentationText::tr("Added")
             : required                                                        ? PresentationText::tr("Required configuration")
             : !m_currentSessionExclusionsEffective && row.current == true     ? PresentationText::tr("Inactive this session")
             : row.persistence && !row.next.has_value() && row.current != true ? PresentationText::tr("Unknown")
                                                                               : PresentationText::tr("Configured");
    }
    case BadgeRole:
      return static_cast<int>(row.badge);
    case RequiredRole:
      return kind() == Kind::Registry && app::isFileStagingRegistryRoot(row.path) && m_editor->fileStagingRegistryRootRequired();
    case PersistenceRole:
      return row.persistence ? QVariant(static_cast<int>(*row.persistence)) : QVariant();
    default:
      return {};
  }
}

void ExclusionListViewModel::setCurrentSessionExclusionsEffective(const bool effective) {
  if (m_currentSessionExclusionsEffective == effective) return;
  m_currentSessionExclusionsEffective = effective;
  if (!m_rows.isEmpty()) emit dataChanged(index(0), index(rowCount() - 1), {Qt::ToolTipRole, StatusTextRole});
}

void ExclusionListViewModel::setCommitAvailability(const bool enabled, QString reason) {
  if (enabled) reason.clear();
  if (m_editor->commitEnabled() == enabled && m_commitRestriction == reason) return;
  m_commitRestriction = std::move(reason);
  m_editor->setCommitEnabled(enabled);
  emit commitAvailabilityChanged();
}

void ExclusionListViewModel::retranslate() {
  if (!m_rows.isEmpty()) emit dataChanged(index(0), index(rowCount() - 1), {Qt::DisplayRole, Qt::ToolTipRole, StatusTextRole});
}

void ExclusionListViewModel::rebuildRows() {
  const auto editor = m_editor;
  m_rebuildGate.run(this, [this, editor] {
    const QPointer self(this);
    const auto& state = draft();
    QHash<QString, qsizetype> positions;
    QList<Row> rows;
    const auto collect = [&](const auto& paths, auto Row::* membership) {
      for (const auto& path : paths) {
        const auto key = state.identityKey(path);
        auto position = positions.find(key);
        if (position == positions.end()) {
          position = positions.insert(key, rows.size());
          Row row;
          row.path = path;
          if (!state.currentBaselineKnown()) row.current.reset();
          if (!state.nextBaselineKnown()) row.next.reset();
          rows.append(std::move(row));
        }
        rows[*position].*membership = true;
      }
    };
    // Keep the first spelling while collecting all session and draft membership.
    collect(state.added(), &Row::userAdded);
    collect(state.removed(), &Row::userRemoved);
    collect(state.current(), &Row::current);
    collect(state.next(), &Row::next);
    if (kind() == Kind::Registry) {
      const auto appendPersistence = [&](PersistenceItem item, const app::PersistenceFlagDraft& flag) {
        if (!flag.visible()) return;
        Row row;
        row.persistence = item;
        row.current = flag.baseCurrent;
        row.next = flag.baseNext;
        row.userAdded = flag.pendingNext == true;
        row.userRemoved = flag.pendingNext == false;
        rows.append(std::move(row));
      };
      appendPersistence(PersistenceItem::DomainSecretKey, state.domainSecretKey);
      appendPersistence(PersistenceItem::Tscal, state.tscal);
    }
    for (auto& row : rows) {
      if (row.userAdded || row.userRemoved) {
        row.badge = row.userAdded ? ItemBadge::Add : ItemBadge::Remove;
      } else if (row.current.has_value() && row.next.has_value()) {
        if (!*row.current && *row.next)
          row.badge = ItemBadge::Add;
        else if (*row.current && !*row.next)
          row.badge = ItemBadge::Remove;
      }
      row.status = row.badge == ItemBadge::Add ? ItemStatus::Added : row.badge == ItemBadge::Remove ? ItemStatus::Removed : ItemStatus::Normal;
      if (kind() == Kind::File) {
        const auto path = absoluteFilePath(row.path);
        const auto entry = m_fileKinds.value(path).value_or(app::ExclusionEditor::fileEntryKindHint(path));
        row.isDirectory = entry == app::ExclusionEditor::FileEntryKind::Directory;
        row.icon = row.isDirectory ? ":/icons/folder.svg" : ":/icons/file.svg";
      } else {
        row.icon = row.persistence == PersistenceItem::DomainSecretKey ? ":/icons/key.svg"
                   : row.persistence == PersistenceItem::Tscal         ? ":/icons/license.svg"
                                                                       : ":/icons/registry.svg";
      }
    }
    const auto orderKey = [this](const Row& row) {
      const bool stagingRoot = kind() == Kind::Registry && app::isFileStagingRegistryRoot(row.path);
      const int status = row.status == ItemStatus::Removed ? 0 : row.status == ItemStatus::Added ? 1 : 2;
      const int persistenceOrder = !row.persistence ? 2 : *row.persistence == PersistenceItem::DomainSecretKey ? 0 : 1;
      return std::tuple{stagingRoot, status, persistenceOrder};
    };
    std::stable_sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) {
      const auto left = orderKey(a);
      const auto right = orderKey(b);
      if (left != right) return left < right;
      return a.path.compare(b.path, Qt::CaseInsensitive) < 0;
    });
    beginResetModel();
    if (!self) return;
    m_rows = std::move(rows);
    endResetModel();
    if (!self) return;
    queueFileMetadata();
    if (!self) return;
    emit stateChanged();
  });
}

void ExclusionListViewModel::invalidateFileMetadata() {
  ++m_metadataGeneration;
  m_metadata.cancel();
  m_metadataTimer.stop();
  m_fileKinds.clear();
  m_pendingMetadata.clear();
  m_inflightMetadata.clear();
  emit commitAvailabilityChanged();
}
void ExclusionListViewModel::queueFileMetadata() {
  if (kind() != Kind::File || !m_editor->fileEntryKindOperation()) return;
  QSet<QString> active;
  for (const auto& row : std::as_const(m_rows)) active.insert(absoluteFilePath(row.path));
  // Keep observations for this baseline when a draft removal is reversed.
  // A new baseline invalidates both display metadata and menu admission.
  m_pendingMetadata.intersect(active);
  for (const auto& path : std::as_const(active))
    if (!m_fileKinds.contains(path) && !m_inflightMetadata.contains(path)) m_pendingMetadata.insert(path);
  // One event-turn collects all synchronous additions before starting I/O.
  if (!m_pendingMetadata.isEmpty() && !m_metadata.isRunning()) m_metadataTimer.start(0);
}
void ExclusionListViewModel::readFileMetadata() {
  if (m_metadata.isRunning() || m_pendingMetadata.isEmpty()) return;
  auto read = m_editor->fileEntryKindOperation();
  if (!read) return;
  const auto paths = std::exchange(m_pendingMetadata, {});
  m_inflightMetadata = paths;
  const auto generation = m_metadataGeneration;
  m_metadata.start(
      [paths, read = std::move(read)](std::stop_token stop) {
        FileKinds kinds;
        for (const auto& path : paths) {
          if (stop.stop_requested()) break;
          kinds.insert(path, read(path));
        }
        return kinds;
      },
      [this, generation](AsyncResult<FileKinds> result) {
        if (generation != m_metadataGeneration) return;
        m_inflightMetadata.clear();
        const auto* observed = std::get_if<FileKinds>(&result);
        if (!observed) return;
        int firstChanged = -1, lastChanged = -1;
        for (int i = 0; i < m_rows.size(); ++i) {
          auto& row = m_rows[i];
          const auto path = absoluteFilePath(row.path);
          const auto found = observed->constFind(path);
          if (found == observed->cend()) continue;
          const auto hint = app::ExclusionEditor::fileEntryKindHint(path);
          const auto observation = found.value();
          m_fileKinds.insert(path, observation);
          const auto kind = observation.value_or(hint);
          const bool isDirectory = kind == app::ExclusionEditor::FileEntryKind::Directory;
          const auto icon = isDirectory ? QStringLiteral(":/icons/folder.svg") : QStringLiteral(":/icons/file.svg");
          if (row.isDirectory == isDirectory && row.icon == icon) continue;
          row.isDirectory = isDirectory;
          row.icon = icon;
          if (firstChanged < 0) firstChanged = i;
          lastChanged = i;
        }
        const QPointer self(this);
        if (firstChanged >= 0) emit dataChanged(index(firstChanged), index(lastChanged), {IconResourceRole, Qt::ToolTipRole});
        if (!self || generation != m_metadataGeneration) return;
        emit commitAvailabilityChanged();
        if (self && generation == m_metadataGeneration) queueFileMetadata();
      });
}

QString ExclusionListViewModel::rowToolTip(const Row& row) const {
  QString tooltip;
  if (row.persistence) {
    tooltip = PresentationText::tr("Excluded by default; change it anytime.") + '\n';
  } else {
    const QString full = kind() == Kind::File ? absoluteFilePath(row.path) : row.path;
    if (kind() == Kind::File)
      tooltip = (row.isDirectory ? PresentationText::tr("Folder: %1") : PresentationText::tr("File: %1")).arg(full) + '\n';
    else if (app::isFileStagingRegistryRoot(full) && m_editor->fileStagingRegistryRootRequired())
      tooltip = PresentationText::tr("File staging relies on this registry exclusion to preserve its list across restarts.") + '\n';
    else
      tooltip = PresentationText::tr("Registry: %1").arg(full) + '\n';
  }
  const auto excluded = PresentationText::tr("Excluded");
  const auto notExcluded = PresentationText::tr("Not excluded");
  const auto unknown = PresentationText::tr("Unknown");
  const auto currentText = row.current == true && !m_currentSessionExclusionsEffective ? PresentationText::tr("Configured, inactive this session")
                           : !row.current.has_value()                                  ? unknown
                           : *row.current                                              ? excluded
                                                                                       : notExcluded;
  const auto nextText = !row.next.has_value() ? unknown : *row.next ? excluded : notExcluded;
  tooltip += '\n' + PresentationText::tr("Current session: %1\nNext session: %2").arg(currentText, nextText);
  if (!m_currentSessionExclusionsEffective && row.current == true)
    tooltip += '\n' + PresentationText::tr("This exclusion is configured but does not bypass protection in the current session.");
  if (!row.persistence && !((row.next == true && !row.userRemoved) || row.userAdded)) {
    const auto& state = draft();
    const auto selfKey = state.identityKey(row.path);
    QStringList otherNext;
    for (const auto& entry : state.next())
      if (!state.isRemoved(entry) && state.identityKey(entry) != selfKey) otherNext.append(entry);
    for (const auto& entry : state.added())
      if (state.identityKey(entry) != selfKey) otherNext.append(entry);
    QString coveredBy;
    if (kind() == Kind::File) {
      const auto coverage = app::fileExclusionCoverage(otherNext, absoluteFilePath(row.path), state.fileVolumes());
      coveredBy = coverage.directWriteExclusion;
    } else {
      coveredBy = app::knownRegistryDirectWriteExclusion(otherNext, row.path);
    }
    if (!coveredBy.isEmpty()) tooltip += '\n' + PresentationText::tr("Next session: Still covered by %1").arg(coveredBy);
  }
  if (row.userAdded || row.userRemoved)
    tooltip += '\n' + PresentationText::tr("Pending change: %1").arg(row.userAdded ? PresentationText::tr("Add") : PresentationText::tr("Remove"));
  return tooltip;
}
}  // namespace uwf::presentation

#include "moc_ExclusionListViewModel.cpp"
