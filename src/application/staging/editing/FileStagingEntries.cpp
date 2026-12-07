// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/staging/editing/FileStagingEntries.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/paths/PathPolicy.h"

namespace uwf::app {

bool isAbsoluteLocalFileStagingPath(const QString& path) { return paths::parseLocalFilePath(path).has_value(); }

FileStagingEntryKey fileStagingEntryKey(const FileStagingEntry& entry) {
  return {entry.kind, ObjectIdentity(isAbsoluteLocalFileStagingPath(entry.path) ? paths::normalize(entry.path) : entry.path)};
}

QString fileStagingObjectPath(const FileStagingEntry& entry) {
  return entry.fileTarget ? paths::volumeFilePath({entry.fileTarget->volumeId, entry.fileTarget->relativePath})
                          : (isAbsoluteLocalFileStagingPath(entry.path) ? paths::normalize(entry.path) : entry.path);
}

namespace {
bool isValidCoveringDirectory(const FileStagingEntry& entry) {
  // Keep invalid stored selections visible for rejection/removal. In
  // particular, a forbidden volume-root entry must not swallow valid files.
  return entry.kind == FileStagingKind::Directory && isAbsoluteLocalFileStagingPath(entry.path) && !entry.path.contains(QChar::Null) &&
         !paths::isDriveRoot(entry.path) && (!entry.fileTarget || entry.fileTarget->relativePath != QStringLiteral("\\"));
}
bool hasCoveringDirectory(const FileStagingEntry& entry, const std::set<ObjectIdentity>& directories) {
  const auto objectPath = fileStagingObjectPath(entry);
  for (qsizetype separator = objectPath.indexOf(u'\\'); separator >= 0; separator = objectPath.indexOf(u'\\', separator + 1)) {
    // Preserve the separator in a drive root; it is part of its identity.
    const auto length = separator == 2 && objectPath[1] == u':' ? separator + 1 : separator;
    if (length < objectPath.size() && directories.contains(ObjectIdentity(objectPath.left(length)))) return true;
  }
  return false;
}
}  // namespace

FileStagingDirectoryIndex::FileStagingDirectoryIndex(const QList<FileStagingEntry>& entries) {
  for (const auto& candidate : entries) insert(candidate);
}

void FileStagingDirectoryIndex::insert(const FileStagingEntry& entry) {
  if (isValidCoveringDirectory(entry)) m_directories.insert(ObjectIdentity(fileStagingObjectPath(entry)));
}

bool FileStagingDirectoryIndex::covers(const FileStagingEntry& entry) const { return !m_directories.empty() && hasCoveringDirectory(entry, m_directories); }

bool isCoveredByFileStagingDirectory(const FileStagingEntry& entry, const QList<FileStagingEntry>& entries) {
  return FileStagingDirectoryIndex(entries).covers(entry);
}

QList<FileStagingEntry> normalizeFileStagingEntries(const QList<FileStagingEntry>& entries, const CommitTraversalSource* source,
                                                    QList<FileStagingEntry>* covered) {
  std::map<ObjectIdentity, FileStagingEntry> objects;
  for (const auto& entry : entries) {
    const bool validSelection = (entry.kind == FileStagingKind::File || entry.kind == FileStagingKind::Directory) && isAbsoluteLocalFileStagingPath(entry.path);
    FileStagingEntry normalized{entry.kind, validSelection ? paths::normalize(entry.path) : entry.path, validSelection ? entry.fileTarget : std::nullopt};
    // A GUID address supplies its own volume identity even while that volume is
    // offline. A drive-addressed path needs a current mount observation.
    const auto explicitAddress = validSelection ? paths::resolveVolumeFilePath(normalized.path) : std::nullopt;
    const auto explicitTarget = explicitAddress ? std::optional{FileCommitTarget{explicitAddress->volume, explicitAddress->relativePath}} : std::nullopt;
    if (!normalized.fileTarget && explicitTarget) normalized.fileTarget = explicitTarget;
    if (source) {
      normalized.fileTarget = explicitTarget;
      if (validSelection) {
        try {
          normalized.fileTarget = bindFileCommitTarget(*source, {CommitTargetKind::File, normalized.path, {}, {}}).fileTarget;
        } catch (const std::exception&) {
          // Offline and malformed stored names remain visible and removable.
        }
      }
    }
    const auto [found, inserted] = objects.try_emplace(ObjectIdentity(fileStagingObjectPath(normalized)), normalized);
    if (!inserted &&
        (found->second.kind != normalized.kind || (!found->second.fileTarget && normalized.fileTarget) ||
         (found->second.fileTarget.has_value() == normalized.fileTarget.has_value() && normalized.path.compare(found->second.path, Qt::CaseSensitive) < 0)))
      found->second = std::move(normalized);
  }
  std::set<ObjectIdentity> directories;
  for (const auto& [identity, entry] : objects)
    if (isValidCoveringDirectory(entry)) directories.insert(identity);

  QList<FileStagingEntry> result;
  result.reserve(static_cast<qsizetype>(objects.size()));
  for (auto& [identity, entry] : objects) {
    (void)identity;
    if (!hasCoveringDirectory(entry, directories))
      result.append(std::move(entry));
    else if (covered)
      covered->append(std::move(entry));
  }
  std::ranges::sort(result, [](const auto& left, const auto& right) { return ObjectIdentity(left.path) < ObjectIdentity(right.path); });
  return result;
}
}  // namespace uwf::app
