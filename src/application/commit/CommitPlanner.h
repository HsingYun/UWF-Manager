// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <exception>

#include "application/commit/contracts/CommitPlan.h"
#include "application/commit/contracts/CommitTraversalSource.h"

namespace uwf::app {
struct CommitSkipTemplates {
  QString reparsePoint;
  QString fileAlreadyPersistent;
  QString registryAlreadyPersistent;
  QString fileExcludedPattern;
  QString registryExcludedPattern;
};
struct CommitMessageTemplates {
  QString invalidArgument;
  QString unknownError;
  QString targetNotFound;
  QString fileTypeChanged;
  QString directoryTypeChanged;
  QString directoryCaseCollisionPattern;
  QString registryTargetNotPreserved;
  QString registryAlreadyPersistentDeletion;
  QString registryFilterMissing;
  QString registryExcludedPattern;
  QString volumeRootDeletion;
  QString fileAlreadyPersistentDeletion;
  QString volumeRecordMissingPattern;
  QString fileExcludedPattern;
  QString folderNotEmpty;
  QString registryKeyHasSubkeys;
  QString registryKeyHasNewValues;
};
[[nodiscard]] CommitSkipTemplates captureCommitSkipTemplates();
[[nodiscard]] CommitMessageTemplates captureCommitMessageTemplates();
[[nodiscard]] QString formatCommitSkip(const CommitNode& node, const CommitSkipTemplates& templates);
[[nodiscard]] QString describeCommitSkip(const CommitNode& node);
[[nodiscard]] QString formatCommitMessage(const CommitMessage& message, const CommitMessageTemplates& templates);
[[nodiscard]] QString formatCommitMessage(const CommitMessage& message);
[[nodiscard]] QString formatCommitException(const std::exception_ptr& failure);
[[nodiscard]] CommitPlan prepareCommit(const CommitRequest& request, const CommitTraversalSource& source, CommitPlan previous, std::stop_token stop,
                                       const CommitPreparationProgress& progress);
}  // namespace uwf::app
