// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <cstddef>
#include <map>
#include <set>
#include <stop_token>
#include <vector>

#include "application/commit/contracts/CommitPlan.h"
#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "application/uwf/contracts/UwfMaintenanceRepository.h"

namespace uwf::app {

class FileStagingCommitOperation;
class FileStagingCommitter;

// Freeze the discovered file set; later directory additions are excluded from
// this batch. Skipped entries and scan failures remain explicit results.
class FileStagingCommitPlan {
 public:
  [[nodiscard]] std::size_t fileCount() const { return static_cast<std::size_t>(m_files.size()); }

 private:
  friend class FileStagingCommitter;
  friend class FileStagingCommitOperation;

  QList<CommitNode> m_files;
  QList<CommitNode> m_pausedTargets;
  QList<CommitNode> m_persistentTargets;
  QList<CommitNode> m_selectedTargets;
  QList<CommitNode> m_excludedTargets;
  std::set<std::string> m_exclusionSkippedVolumes;
  std::vector<std::shared_ptr<UwfVolumeTarget>> m_volumes;
  std::size_t m_discoveredFiles = 0;
  std::size_t m_skippedFiles = 0;
  std::size_t m_skippedEntries = 0;
  AutomaticCommitSummary m_automaticCommit{};
  std::map<std::string, AutomaticCommitDisposition> m_dispositions;
  QList<FileStagingCommitFailure> m_failures;
};

// Synchronous execution primitive. FileStagingTask runs it on a worker and
// publishes progress; callers must not execute provider calls on the UI thread.
class FileStagingCommitOperation {
 public:
  [[nodiscard]] bool finished() const { return m_nextFile >= m_files.size(); }
  [[nodiscard]] std::size_t totalFiles() const { return static_cast<std::size_t>(m_files.size()); }
  [[nodiscard]] std::size_t processedFiles() const { return static_cast<std::size_t>(m_nextFile); }
  [[nodiscard]] const FileStagingCommitResult& result() const { return m_result; }
  [[nodiscard]] const AutomaticCommitProposal& proposal() const { return m_proposal; }

  // Return the processed path; calling after finished() is a logic error.
  [[nodiscard]] QString advance(std::stop_token stop = {});

 private:
  friend class FileStagingCommitter;

  FileStagingCommitOperation(std::shared_ptr<UwfMaintenanceRepository> repository, std::shared_ptr<const CommitTraversalSource> source,
                             FileStagingCommitPlan plan, bool includeProposal = true);

  std::shared_ptr<UwfMaintenanceRepository> m_repository;
  std::shared_ptr<const CommitTraversalSource> m_source;
  QList<CommitNode> m_files;
  std::vector<std::shared_ptr<UwfVolumeTarget>> m_volumes;
  qsizetype m_nextFile = 0;
  FileStagingCommitResult m_result;
  AutomaticCommitProposal m_proposal{};
};

// Expand saved entries without following reparse points; deduplicate overlapping
// selections by object identity. The power workflow decides whether failures permit shutdown.
class FileStagingCommitter {
 public:
  FileStagingCommitter(std::shared_ptr<UwfMaintenanceRepository> repository, std::shared_ptr<const CommitTraversalSource> source);

  [[nodiscard]] UwfCapability uwfCapability() const { return m_repository->uwfCapability(); }

  // Resolve durability first so already-persistent directories skip recursive
  // enumeration, then scan remaining selections into a frozen commit plan.
  // Provider snapshot failures propagate to the batch owner, without target results.
  [[nodiscard]] FileStagingCommitPlan plan(const QList<app::FileStagingEntry>& entries, std::stop_token stop = {}) const;
  // Reuse scanned objects, discovering only scopes which were previously skipped
  // and now need a commit. The updated plan remains available for confirmation.
  [[nodiscard]] FileStagingCommitOperation revalidate(FileStagingCommitPlan& plan, std::stop_token stop = {}, bool includeProposal = true) const;

 private:
  std::shared_ptr<UwfMaintenanceRepository> m_repository;
  std::shared_ptr<const CommitTraversalSource> m_source;
};

}  // namespace uwf::app
