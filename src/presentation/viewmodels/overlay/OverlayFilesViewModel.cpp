// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/viewmodels/overlay/OverlayFilesViewModel.h"

#include <QDateTime>
#include <QPointer>
#include <QTextStream>
#include <algorithm>
#include <stdexcept>
#include <utility>

#include "application/identity/contracts/ObjectIdentity.h"
#include "application/overlay/files/OverlayFileCatalog.h"
#include "application/paths/PathPolicy.h"
#include "foundation/logging/Log.h"
#include "foundation/paths/DriveLetter.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/viewmodels/common/ByteFormat.h"
#include "presentation/viewmodels/common/FileCommitDecision.h"
#include "presentation/viewmodels/common/PresentationText.h"
#include "presentation/viewmodels/common/TextFileExport.h"

namespace uwf::presentation {
using app::OverlayFileEntry;
namespace {
QString kindText(const app::OverlayFileKind kind) {
  switch (kind) {
    case app::OverlayFileKind::SystemMetadata:
      return PresentationText::tr("System metadata");
    case app::OverlayFileKind::Directory:
      return PresentationText::tr("Folder");
    case app::OverlayFileKind::File:
      return PresentationText::tr("File");
  }
  return PresentationText::tr("Unknown");
}

}  // namespace
OverlayFilesViewModel::OverlayFilesViewModel(const QString& driveLetter, const QString& volumeGuid, std::shared_ptr<app::OverlayFilesQueryManager> queries,
                                             app::TextFileWriter textFileWriter)
    : m_driveLetter(QString::fromStdString(drive::normalize(driveLetter.toStdString()))),
      m_volumeGuid(volumeGuid),
      m_queries(std::move(queries)),
      m_textFileWriter(std::move(textFileWriter)) {
  if (!m_queries) throw std::invalid_argument("overlay file query manager is required");
}
OverlayFilesViewModel::~OverlayFilesViewModel() = default;
void OverlayFilesViewModel::setCommitAvailability(const bool allowed, QString reason) {
  if (allowed) reason.clear();
  if (m_commitsAllowed == allowed && m_commitRestriction == reason) return;
  m_commitsAllowed = allowed;
  m_commitRestriction = std::move(reason);
  emit commitAvailabilityChanged();
}
void OverlayFilesViewModel::setFileExclusions(std::vector<std::string> exclusions) {
  if (m_fileExclusions == exclusions) return;
  m_fileExclusions = std::move(exclusions);
  emit commitAvailabilityChanged();
}
namespace {
const app::OverlayFileEntry* findCatalogEntry(const QVector<app::OverlayFileEntry>& entries, const QString& path) {
  const auto it = std::ranges::lower_bound(
      entries, path, [](const auto& left, const auto& right) { return app::compareObjectNames(left, right) < 0; }, &app::OverlayFileEntry::absolutePath);
  if (it != entries.cend() && app::equalObjectNames(it->absolutePath, path)) return &*it;
  return nullptr;
}
}  // namespace
OverlayFilesViewModel::CommitDecision OverlayFilesViewModel::commitDecision(const QString& path) const {
  const auto* entry = findCatalogEntry(m_catalog.entries, path);
  if (entry && app::overlayFileKind(*entry) == app::OverlayFileKind::SystemMetadata) {
    return {false, true, {}, {}, PresentationText::tr("System metadata is for diagnosis only and cannot be committed.")};
  }
  const auto target = commitTarget(path);
  if ((entry && app::paths::isDriveRoot(entry->absolutePath)) || (target && app::paths::stripTrailingSeparators(target->relativePath.toStdString()).empty())) {
    return {false, true, {}, {}, PresentationText::tr("A volume root is shown for diagnosis only and cannot be committed.")};
  }
  if (!m_commitsAllowed) {
    return {false, false, {}, {}, m_commitRestriction.isEmpty() ? PresentationText::tr("UWF is currently unavailable") : m_commitRestriction};
  }
  if (m_state != ContentLoadState::Ready || !entry || !target) return {};
  const auto evaluated = evaluateVolumeFileCommit({m_commitsAllowed, m_commitRestriction, m_fileExclusions, m_driveLetter}, *target);
  return {evaluated.allowed, false, evaluated.targetPath, evaluated.fileTarget, evaluated.restriction};
}
bool OverlayFilesViewModel::canCommit(const QString& path) const { return commitDecision(path).allowed; }
std::optional<app::paths::VolumeFilePath> OverlayFilesViewModel::commitTarget(const QString& path) const {
  if (!app::paths::parseLocalFilePath(path)) return std::nullopt;
  const auto owner = app::paths::resolveVolumeFilePath(QStringLiteral("\\"), {}, m_volumeGuid.toStdString());
  if (!owner) return std::nullopt;
  const auto target = app::paths::resolveVolumeFilePath(path, {{m_driveLetter, owner->volume}});
  if (!target || target->volume != owner->volume) return std::nullopt;
  return target;
}
QString OverlayFilesViewModel::commitRestriction(const QString& path) const { return commitDecision(path).restriction; }
void OverlayFilesViewModel::requestCommit(const QString& path) {
  if (const auto decision = commitDecision(path); decision.allowed && !decision.targetPath.isEmpty())
    emit commitFileRequested(decision.targetPath, decision.fileTarget);
}
void OverlayFilesViewModel::startLoading() {
  m_subscription.cancel();
  m_worker.cancel();
  const auto generation = m_loading.begin();
  m_state = ContentLoadState::Loading;
  m_failure.reset();
  QPointer<OverlayFilesViewModel> self(this);
  emit loadingStarted();
  if (!self || !m_loading.isCurrent(generation)) return;
  try {
    auto subscription = m_queries->subscribe(m_volumeGuid, this, [self, generation](app::OverlayFilesQueryManager::Result result) {
      if (self) self->onQueryFinished(generation, std::move(result));
    });
    if (!self || !m_loading.isCurrent(generation)) return;
    m_subscription = std::move(subscription);
  } catch (...) {
    const auto failure = std::current_exception();
    m_loading.publish(generation, [self, generation, failure] {
      if (self) self->onLoadFinished(generation, failure, FailureStage::Subscribe);
    });
  }
}
void OverlayFilesViewModel::onQueryFinished(const LoadingGate::Ticket generation, app::OverlayFilesQueryManager::Result result) {
  if (!m_loading.isCurrent(generation)) return;
  const QPointer self(this);
  if (const auto* failure = std::get_if<std::exception_ptr>(&result)) {
    m_loading.publish(generation, [self, generation, failure = *failure] {
      if (self) self->onLoadFinished(generation, failure, FailureStage::Query);
    });
    return;
  }
  auto entries = std::get<std::shared_ptr<const QVector<OverlayFileEntry>>>(std::move(result));
  m_worker.start(
      [driveLetter = m_driveLetter, entries = std::move(entries)](std::stop_token token) {
        if (token.stop_requested()) return app::OverlayFileCatalog{};
        return app::buildOverlayFileCatalog(driveLetter, *entries);
      },
      [this, self, generation](LoadResult result) mutable {
        m_loading.publish(generation, [self, generation, result = std::move(result)]() mutable {
          if (self) self->onLoadFinished(generation, std::move(result), FailureStage::Catalog);
        });
      });
}
void OverlayFilesViewModel::cancelLoading() {
  m_subscription.cancel();
  m_worker.cancel();
  const bool activeLoad = loading();
  if (!activeLoad && !m_publishGate.active()) return;
  const bool notifyStop = activeLoad || m_state == ContentLoadState::Loading;
  m_loading.cancel();
  if (notifyStop) {
    m_state = ContentLoadState::Canceled;
    emit loadingStopped();
  }
}
void OverlayFilesViewModel::retranslate() {
  emit headerDataChanged(Qt::Horizontal, 0, 2);
  if (rowCount() > 0) emit dataChanged(index(0, 1), index(rowCount() - 1, 1), {Qt::DisplayRole, FullTextRole});
}
QString OverlayFilesViewModel::errorHint() const {
  if (!m_failure) return {};
  switch (m_failure->kind) {
    case app::OverlayFilesFailure::Kind::CompletionUnknown:
      return PresentationText::tr("The previous enumeration may still be running. Another read cannot start yet.");
    case app::OverlayFilesFailure::Kind::Unavailable:
      return PresentationText::tr("The UWF service is unavailable while enumerating overlay files.");
    case app::OverlayFilesFailure::Kind::ResourcesOrUnsupported:
      return PresentationText::tr(
          "Out of memory, or this operation is not supported. This feature requires an NTFS volume; close memory-intensive applications and try again.");
    default:
      return {};
  }
}
QString OverlayFilesViewModel::errorDetail() const {
  if (!m_failure) return {};
  const QString error = m_failure->kind == app::OverlayFilesFailure::Kind::Unexpected
                            ? PresentationText::tr("Unexpected error while enumerating overlay files.")
                            : m_failure->detail;
  return (errorHint().isEmpty() ? PresentationText::tr("Failed: %1") : PresentationText::tr("Raw error: %1")).arg(error);
}
QString OverlayFilesViewModel::errorText() const {
  const auto hint = errorHint();
  const auto detail = errorDetail();
  return hint.isEmpty() ? detail : QStringLiteral("%1\n\n%2").arg(hint, detail);
}
void OverlayFilesViewModel::onLoadFinished(const LoadingGate::Ticket generation, LoadResult result, const FailureStage failureStage) {
  m_publishGate.publish(this, PendingLoad{generation, std::move(result), failureStage}, [this](PendingLoad next) {
    if (m_loading.isCurrent(next.generation)) publishLoad(next.generation, std::move(next.result), next.failureStage);
  });
}
void OverlayFilesViewModel::publishLoad(const LoadingGate::Ticket generation, LoadResult result, const FailureStage failureStage) {
  QPointer<OverlayFilesViewModel> self(this);
  if (const auto* failure = std::get_if<std::exception_ptr>(&result)) {
    const auto classified = app::classifyOverlayFilesFailure(*failure);
    if (classified.kind == app::OverlayFilesFailure::Kind::Canceled) {
      m_state = ContentLoadState::Canceled;
      emit loadingStopped();
      return;
    }
    m_failure = classified;
    {
      // OverlayFilesQueryManager already logged backend query failures at Error level.
      // Log subscription and post-enumeration catalog-build failures at Error level so
      // release logs never show only "enumeration completed" when view loading fails.
      const char level = failureStage == FailureStage::Query ? 'D' : 'E';
      const char* const event = failureStage == FailureStage::Catalog     ? "catalog build failed"
                                : failureStage == FailureStage::Subscribe ? "subscription failed"
                                                                          : "view load failed";
      LogStream log(level, "overlay-files");
      log << event << ": volume=" << m_volumeGuid.toStdString() << " error=";
      logQuoted(log, classified.detail.isEmpty() ? std::string("unexpected overlay enumeration error") : classified.detail.toStdString());
    }
    m_state = ContentLoadState::Failed;
    emit loadingStopped();
    if (!self || !m_loading.isCurrent(generation)) return;
    emit loadFailed(errorText());
    return;
  }
  beginResetModel();
  if (!self) return;
  if (!m_loading.isCurrent(generation)) {
    endResetModel();
    return;
  }
  m_catalog = std::get<app::OverlayFileCatalog>(std::move(result));
  m_state = m_catalog.entries.isEmpty() ? ContentLoadState::Empty : ContentLoadState::Ready;
  m_loaded = true;
  endResetModel();
  if (!self || !m_loading.isCurrent(generation)) return;
  emit loadingStopped();
  if (!self || !m_loading.isCurrent(generation)) return;
  emit entriesLoaded();
}
int OverlayFilesViewModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : static_cast<int>(m_catalog.entries.size()); }
int OverlayFilesViewModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : 3; }
QVariant OverlayFilesViewModel::headerData(const int section, const Qt::Orientation orientation, const int role) const {
  if (orientation != Qt::Horizontal || section < 0 || section >= 3) return {};
  if (role == Qt::TextAlignmentRole) return static_cast<int>((section == 2 ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
  if (role != Qt::DisplayRole) return {};
  return section == 0 ? PresentationText::tr("Name and location") : section == 1 ? PresentationText::tr("Type") : PresentationText::tr("Size");
}
QVariant OverlayFilesViewModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.model() != this || index.column() < 0 || index.column() >= 3 || index.row() < 0 || index.row() >= rowCount()) return {};
  const auto& entry = m_catalog.entries[index.row()];
  if (role == FullTextRole)
    return index.column() == 0 ? entry.absolutePath : index.column() == 1 ? kindText(app::overlayFileKind(entry)) : formatBytes(entry.fileSize);
  if (role == Qt::DisplayRole) {
    if (index.column() == 0) {
      const auto name = app::paths::fileName(entry.absolutePath);
      return name.isEmpty() ? entry.absolutePath : name;
    }
    if (index.column() == 1) return kindText(app::overlayFileKind(entry));
    if (entry.fileSize == 0) return QStringLiteral("—");
    return formatBytes(entry.fileSize, ByteDisplay::OverlayColumn);
  }
  if (role == SecondaryTextRole && index.column() == 0) {
    return app::paths::fileName(entry.absolutePath).isEmpty() ? QString{} : app::paths::windowsSeparators(app::paths::parentDirectory(entry.absolutePath));
  }
  if (role == Qt::TextAlignmentRole) return static_cast<int>((index.column() == 2 ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
  if (role == StatusRole && index.column() > 0) return static_cast<int>(ItemStatus::Muted);
  if (role == MonospaceRole) return index.column() == 2;
  if (role == Qt::ToolTipRole || role == PathRole) return entry.absolutePath;
  if (role == DirectoryRole) return entry.isDirectory;
  if (role == SystemMetadataRole) return entry.isSystemMetadata;
  if (role == IconResourceRole && index.column() == 0) return entry.isDirectory ? QStringLiteral(":/icons/folder.svg") : QStringLiteral(":/icons/file.svg");
  return {};
}
namespace {
QString exportContent(const QString& driveLetter, const app::OverlayFileCatalog& catalog) {
  QString content;
  {
    QTextStream ts(&content);
    ts << "# UWF overlay files for " << driveLetter << '\n';
    ts << "# Generated " << QDateTime::currentDateTime().toString(Qt::ISODate) << '\n';
    ts << "# " << catalog.entries.size() << " entries, total " << formatExportBytes(catalog.totalBytes) << '\n';
    ts << "# Note: list is approximate; files smaller than the disk cluster size (typically 4 KB) may be missing.\n";
    ts << "#\n";
    ts << "# type\tsize_bytes\tsize_human\tpath\n";
    for (const auto& e : catalog.entries) {
      ts << app::overlayFileKindCode(app::overlayFileKind(e)) << '\t' << e.fileSize << '\t' << formatExportBytes(e.fileSize) << '\t' << e.absolutePath << '\n';
    }
  }
  return content;
}
}  // namespace
void OverlayFilesViewModel::exportFile(const QString& path) {
  if (m_export.isRunning()) return;
  if (!canExport()) {
    emit exportFinished(path, 0, PresentationText::tr("Export failed"));
    return;
  }
  startTextFileExport(
      m_export, path, m_textFileWriter, [driveLetter = m_driveLetter, catalog = m_catalog] { return exportContent(driveLetter, catalog); },
      [this, path, count = m_catalog.entries.size()](QString error) { emit exportFinished(path, count, error); });
  emit exportStarted();
}
}  // namespace uwf::presentation

#include "moc_OverlayFilesViewModel.cpp"
