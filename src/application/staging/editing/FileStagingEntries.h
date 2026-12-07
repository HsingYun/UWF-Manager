// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <set>
#include <utility>

#include "application/identity/contracts/ObjectIdentity.h"
#include "application/staging/contracts/FileStagingTypes.h"

namespace uwf::app {
class CommitTraversalSource;

using FileStagingEntryKey = std::pair<FileStagingKind, ObjectIdentity>;
[[nodiscard]] FileStagingEntryKey fileStagingEntryKey(const FileStagingEntry& entry);
// The same physical object can have multiple mounted display paths. A missing
// observation retains its display identity solely for recovery/removal.
[[nodiscard]] QString fileStagingObjectPath(const FileStagingEntry& entry);

// Prebuilt directory index for repeated ancestor coverage checks.
class FileStagingDirectoryIndex final {
 public:
  FileStagingDirectoryIndex() = default;
  explicit FileStagingDirectoryIndex(const QList<FileStagingEntry>& entries);
  void insert(const FileStagingEntry& entry);
  [[nodiscard]] bool empty() const noexcept { return m_directories.empty(); }
  [[nodiscard]] bool covers(const FileStagingEntry& entry) const;

 private:
  std::set<ObjectIdentity> m_directories;
};

// Deduplicate selected objects, retaining the first spelling unless a later
// selection changes its kind. Selected directories cover descendants. Normalize
// staging paths, not exclusion patterns; raw storage is retained separately.
[[nodiscard]] QList<FileStagingEntry> normalizeFileStagingEntries(const QList<FileStagingEntry>& entries, const CommitTraversalSource* source = nullptr,
                                                                  QList<FileStagingEntry>* covered = nullptr);
[[nodiscard]] bool isCoveredByFileStagingDirectory(const FileStagingEntry& entry, const QList<FileStagingEntry>& entries);
}  // namespace uwf::app
