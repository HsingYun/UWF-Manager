// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <utility>
#include <vector>

#include "application/paths/PathPolicy.h"
#include "application/staging/contracts/FileStagingTypes.h"

namespace uwf::app {

struct FileStagingExclusionConflict {
  FileStagingEntry entry;
  QString exclusion;
};
// Shared final-state validation for editors and application plans. Only staging
// object paths are normalized; exclusion patterns remain exact provider data.
[[nodiscard]] std::optional<FileStagingExclusionConflict> firstFileStagingExclusionConflict(const QList<FileStagingEntry>& entries,
                                                                                            const QStringList& exclusions,
                                                                                            const FileStagingVolumeIdentities& volumes = {});

// Immutable, thread-safe pre-normalized staging index shared between live
// policy queries and off-thread import validation.
class FileStagingConflictIndex final {
 public:
  FileStagingConflictIndex() = default;
  FileStagingConflictIndex(const QList<FileStagingEntry>& entries, FileStagingVolumeIdentities volumes);

  [[nodiscard]] bool empty() const { return m_entries.empty(); }
  [[nodiscard]] std::optional<QString> conflictingStagedPath(const QString& exclusionPath, std::stop_token stop = {}) const;

 private:
  struct PreparedEntry {
    FileStagingKind kind = FileStagingKind::File;
    QString normalizedPath;
    std::optional<paths::VolumeFilePath> object;
    QString relativePath;
    QString dirRoot;
  };
  FileStagingVolumeIdentities m_volumes;
  std::vector<PreparedEntry> m_entries;
};

// Reject staging/exclusion overlap using both management commit-skip and driver
// write-bypass rules. Stored patterns remain unnormalized.
class FileStagingConflictPolicy final : public QObject {
  Q_OBJECT
 public:
  using PrecheckCache = std::map<QString, std::optional<QString>>;
  class ScopedPrecheckCache final {
   public:
    ScopedPrecheckCache(FileStagingConflictPolicy& owner, const PrecheckCache* cache) : m_owner(&owner), m_previous(owner.m_precheckCache) {
      m_owner->m_precheckCache = cache;
    }
    ~ScopedPrecheckCache() {
      if (m_owner) m_owner->m_precheckCache = m_previous;
    }
    ScopedPrecheckCache(const ScopedPrecheckCache&) = delete;
    ScopedPrecheckCache& operator=(const ScopedPrecheckCache&) = delete;
    ScopedPrecheckCache(ScopedPrecheckCache&& other) noexcept : m_owner(std::exchange(other.m_owner, nullptr)), m_previous(other.m_previous) {}
    ScopedPrecheckCache& operator=(ScopedPrecheckCache&&) = delete;

   private:
    QPointer<FileStagingConflictPolicy> m_owner;
    const PrecheckCache* m_previous = nullptr;
  };

  explicit FileStagingConflictPolicy(QObject* parent = nullptr) : QObject(parent) {}
  void setVolumeIdentity(const QString& driveLetter, const std::string& volumeId);
  // The editor owns the live draft. Queries observe it on the owner thread;
  // asynchronous operations capture one immutable projection below.
  void setFileExclusionSource(std::function<QStringList()> source);
  [[nodiscard]] const QList<FileStagingEntry>& stagedEntries() const { return m_stagedEntries; }
  [[nodiscard]] std::shared_ptr<const FileStagingConflictIndex> conflictIndex() const { return m_index; }
  void setStagedEntries(const QList<FileStagingEntry>& entries);

  [[nodiscard]] std::optional<QString> conflictingExclusion(const QString& stagedPath, FileStagingKind kind) const;
  [[nodiscard]] std::optional<QString> conflictingExclusion(const FileStagingEntry& entry) const;
  [[nodiscard]] std::optional<QString> conflictingStagedPath(const QString& exclusionPath) const;
  [[nodiscard]] std::function<std::optional<QString>(const FileStagingEntry&)> exclusionChecker() const {
    return [exclusions = fileExclusions(), volumes = m_volumes](const FileStagingEntry& entry) -> std::optional<QString> {
      const auto conflict = firstFileStagingExclusionConflict({entry}, exclusions, volumes);
      return conflict ? std::optional{conflict->exclusion} : std::nullopt;
    };
  }

 signals:
  void stagedEntriesChanged();

 private:
  void rebuildIndex();
  [[nodiscard]] QStringList fileExclusions() const { return m_fileExclusionSource ? m_fileExclusionSource() : QStringList{}; }
  std::function<QStringList()> m_fileExclusionSource;
  QList<FileStagingEntry> m_stagedEntries;
  FileStagingVolumeIdentities m_volumes;
  std::shared_ptr<const FileStagingConflictIndex> m_index = std::make_shared<const FileStagingConflictIndex>();
  const PrecheckCache* m_precheckCache = nullptr;
};

}  // namespace uwf::app
