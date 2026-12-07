// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/staging/editing/FileStagingConflictPolicy.h"

#include <QStringView>
#include <algorithm>
#include <string_view>
#include <utility>

#include "application/identity/contracts/ObjectIdentity.h"
#include "application/paths/ExclusionCoverage.h"
#include "application/paths/PathPolicy.h"
#include "domain/uwf/contracts/Types.h"
#include "domain/uwf/policies/ExclusionPolicy.h"

namespace uwf::app {

namespace {

std::u16string_view u16View(const QString& text) { return {QStringView(text).utf16(), static_cast<std::size_t>(text.size())}; }

bool conflicts(const QString& pattern, const QString& path, const FileStagingKind kind) {
  return kind == FileStagingKind::Directory ? fileExclusionIntersectsDirectory(pattern, path)
                                            : fileExclusionCoverage(QStringList{pattern}, path).preventsCommit();
}

bool relativeDirectoryContains(const QString& dirRoot, const QString& target) {
  if (dirRoot == QLatin1String("\\")) return target.startsWith(u'\\') && !target.startsWith(QLatin1String("\\\\"));
  if (dirRoot.isEmpty()) return false;
  if (equalObjectNames(target, dirRoot)) return true;
  return target.size() > dirRoot.size() && equalObjectNames(QStringView(target).first(dirRoot.size()), dirRoot) && target.at(dirRoot.size()) == u'\\';
}

QString normalizedDirectoryRoot(QString relativePath) {
  if (relativePath != QLatin1String("\\")) {
    while (relativePath.endsWith(u'\\')) relativePath.chop(1);
  }
  return relativePath;
}

struct PreparedExclusion {
  const QString* raw = nullptr;
  std::optional<paths::VolumeFilePath> address;
  QString patternRoot;
  bool patternRootNormalized = false;
};

PreparedExclusion prepareExclusion(const QString& pattern, const FileStagingVolumeIdentities& volumes) {
  PreparedExclusion prepared;
  prepared.raw = &pattern;
  // A pattern's explicit root chooses its management volume. Resolve only
  // the selected object; never follow mount points inside stored patterns.
  prepared.address = paths::resolveVolumeFilePath(pattern, volumes);
  if (prepared.address) {
    prepared.patternRoot = prepared.address->relativePath;
    if (prepared.patternRoot.endsWith(u'\\')) prepared.patternRoot.chop(1);
    prepared.patternRootNormalized = prepared.patternRoot == paths::normalize(prepared.patternRoot);
  }
  return prepared;
}

template <class Entry>
void fillPreparedEntry(Entry& prepared, const FileStagingEntry& entry, const FileStagingVolumeIdentities& volumes) {
  prepared.kind = entry.kind;
  prepared.normalizedPath = paths::normalize(entry.path);
  prepared.object = entry.fileTarget
                        ? std::optional{paths::VolumeFilePath{compat::normalizeVolumeId(entry.fileTarget->volumeId), entry.fileTarget->relativePath}}
                        : paths::resolveVolumeFilePath(prepared.normalizedPath, volumes);
  if (prepared.object) {
    prepared.relativePath = paths::windowsSeparators(prepared.object->relativePath);
    if (prepared.kind == FileStagingKind::Directory) prepared.dirRoot = normalizedDirectoryRoot(prepared.relativePath);
  }
}

template <class Entry>
bool matchesResolved(const Entry& entry, const PreparedExclusion& exclusion) {
  if (!entry.object || !exclusion.address || entry.object->volume != exclusion.address->volume) return false;
  const auto effects = core::fileExclusionEffects(u16View(exclusion.address->relativePath), u16View(entry.relativePath));
  return effects.managementSkipsCommit || effects.driverBypassesWrites ||
         (entry.kind == FileStagingKind::Directory && exclusion.patternRootNormalized && relativeDirectoryContains(entry.dirRoot, exclusion.patternRoot));
}

}  // namespace

FileStagingConflictIndex::FileStagingConflictIndex(const QList<FileStagingEntry>& entries, FileStagingVolumeIdentities volumes)
    : m_volumes(std::move(volumes)) {
  m_entries.reserve(static_cast<std::size_t>(entries.size()));
  for (const auto& entry : entries) {
    PreparedEntry prepared;
    fillPreparedEntry(prepared, entry, m_volumes);
    m_entries.push_back(std::move(prepared));
  }
}

std::optional<QString> FileStagingConflictIndex::conflictingStagedPath(const QString& exclusionPath, const std::stop_token stop) const {
  if (m_entries.empty()) return std::nullopt;
  const auto exclusion = prepareExclusion(exclusionPath, m_volumes);
  if (exclusion.address) {
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
      if ((i & 63u) == 0 && stop.stop_requested()) return std::nullopt;
      if (matchesResolved(m_entries[i], exclusion)) return m_entries[i].normalizedPath;
    }
    return std::nullopt;
  }
  for (std::size_t i = 0; i < m_entries.size(); ++i) {
    if ((i & 63u) == 0 && stop.stop_requested()) return std::nullopt;
    const auto& entry = m_entries[i];
    if (!m_volumes.empty() && entry.object) continue;
    if (conflicts(exclusionPath, entry.normalizedPath, entry.kind)) return entry.normalizedPath;
  }
  return std::nullopt;
}

std::optional<FileStagingExclusionConflict> firstFileStagingExclusionConflict(const QList<FileStagingEntry>& entries, const QStringList& exclusions,
                                                                              const FileStagingVolumeIdentities& volumes) {
  if (entries.isEmpty() || exclusions.isEmpty()) return std::nullopt;
  std::vector<PreparedExclusion> preparedExclusions;
  preparedExclusions.reserve(static_cast<std::size_t>(exclusions.size()));
  for (const auto& pattern : exclusions) preparedExclusions.push_back(prepareExclusion(pattern, volumes));
  struct StagedTarget {
    FileStagingKind kind = FileStagingKind::File;
    QString normalizedPath;
    std::optional<paths::VolumeFilePath> object;
    QString relativePath;
    QString dirRoot;
  };
  for (const auto& entry : entries) {
    StagedTarget staged;
    fillPreparedEntry(staged, entry, volumes);
    for (const auto& exclusion : preparedExclusions) {
      bool matched = false;
      if (staged.object && exclusion.address)
        matched = matchesResolved(staged, exclusion);
      else if (!exclusion.address && (volumes.empty() || !staged.object))
        // Standalone callers without mount facts retain literal display-path
        // checks; these cannot establish equality between different addresses.
        matched = conflicts(*exclusion.raw, staged.normalizedPath, staged.kind);
      if (matched) return FileStagingExclusionConflict{{staged.kind, staged.normalizedPath}, *exclusion.raw};
    }
  }
  return std::nullopt;
}

void FileStagingConflictPolicy::rebuildIndex() { m_index = std::make_shared<const FileStagingConflictIndex>(m_stagedEntries, m_volumes); }

void FileStagingConflictPolicy::setVolumeIdentity(const QString& driveLetter, const std::string& volumeId) {
  m_volumes.clear();
  if (const auto identity = compat::parseVolumeId(volumeId); identity && !driveLetter.isEmpty()) m_volumes.emplace(driveLetter, *identity);
  rebuildIndex();
}

void FileStagingConflictPolicy::setFileExclusionSource(std::function<QStringList()> source) { m_fileExclusionSource = std::move(source); }

void FileStagingConflictPolicy::setStagedEntries(const QList<FileStagingEntry>& entries) {
  if (std::ranges::equal(m_stagedEntries, entries, [](const auto& left, const auto& right) { return left == right && left.fileTarget == right.fileTarget; }))
    return;
  m_stagedEntries = entries;
  rebuildIndex();
  emit stagedEntriesChanged();
}

std::optional<QString> FileStagingConflictPolicy::conflictingExclusion(const QString& stagedPath, const FileStagingKind kind) const {
  return conflictingExclusion(FileStagingEntry{kind, stagedPath});
}
std::optional<QString> FileStagingConflictPolicy::conflictingExclusion(const FileStagingEntry& entry) const {
  const auto conflict = firstFileStagingExclusionConflict({entry}, fileExclusions(), m_volumes);
  return conflict ? std::optional{conflict->exclusion} : std::nullopt;
}

std::optional<QString> FileStagingConflictPolicy::conflictingStagedPath(const QString& exclusionPath) const {
  if (m_precheckCache) {
    if (const auto found = m_precheckCache->find(exclusionPath); found != m_precheckCache->end()) return found->second;
  }
  return m_index->conflictingStagedPath(exclusionPath);
}

}  // namespace uwf::app

#include "moc_FileStagingConflictPolicy.cpp"
