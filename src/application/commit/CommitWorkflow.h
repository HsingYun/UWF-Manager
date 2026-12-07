// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <functional>
#include <memory>
#include <optional>

#include "application/commit/contracts/CommitPlan.h"
#include "application/commit/contracts/CommitResult.h"
#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/uwf/contracts/UwfMaintenanceRepository.h"

namespace uwf::app {

struct CommitBatchRequest {
  int total = 0;
  std::function<QString(int)> displayOf;
  std::function<CommitTargetResult(int, const QString&)> execute;
};
struct CommitBatchProgress {
  std::function<bool(int)> continueAt;
  std::function<void(int, const QString&)> targetChanged;
  std::function<void(const CommitTargetResult&, const QString&)> completed;
};
struct CommitBatchOutcome {
  int processed = 0;
  int untouched = 0;
};
[[nodiscard]] CommitBatchOutcome executeCommitBatch(const CommitBatchRequest& batch, const CommitBatchProgress& progress);

class CommitWorkflow final {
 public:
  CommitWorkflow(std::shared_ptr<UwfMaintenanceRepository> repository, CommitInteraction interaction, std::shared_ptr<const CommitTraversalSource> source);
  void commitFilePath(const QString& path, std::optional<FileCommitTarget> fileTarget = {}, std::optional<CommitTargetKind> expectedKind = {});
  void commitFileDeletionPath(const QString& path, std::optional<FileCommitTarget> fileTarget = {}, std::optional<CommitTargetKind> expectedKind = {});
  void commitRegistryKey(const QString& key, const std::optional<QString>& valueName);
  void commitRegistryDeletionKey(const QString& key, const std::optional<QString>& valueName);

 private:
  void run(CommitOperation operation, CommitTargetKind kind, const QString& path, const QString& valueName = {},
           std::optional<FileCommitTarget> fileTarget = {}, std::optional<CommitTargetKind> expectedKind = {});
  std::shared_ptr<UwfMaintenanceRepository> m_repository;
  CommitInteraction m_interaction;
  std::shared_ptr<const CommitTraversalSource> m_source;
};
}  // namespace uwf::app
