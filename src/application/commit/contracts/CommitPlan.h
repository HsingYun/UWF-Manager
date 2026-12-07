// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QMetaType>
#include <QStringList>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <tuple>

#include "application/commit/contracts/CommitResult.h"
#include "application/identity/contracts/ObjectIdentity.h"

namespace uwf::app {
using CommitNodeIdentity = std::tuple<CommitTargetKind, ObjectIdentity, ObjectIdentity>;
// Stable execution identity. The display path may be rebound to another volume;
// filesystem observations and UWF dispatch use this volume-relative target.
struct FileCommitTarget {
  std::string volumeId;
  QString relativePath;
  bool operator==(const FileCommitTarget& other) const;
};
enum class CommitSkipReason { None, ReparsePoint, AlreadyPersistent, Excluded, Other };
struct CommitSkip {
  CommitSkipReason reason = CommitSkipReason::None;
  // Optional structured payload (e.g. matching exclusion pattern for Excluded, or custom detail for Other).
  QString detail;
  [[nodiscard]] explicit operator bool() const noexcept { return reason != CommitSkipReason::None; }
  bool operator==(const CommitSkip&) const = default;
};
struct CommitNode {
  CommitTargetKind kind = CommitTargetKind::File;
  QString path;
  QString valueName;
  CommitSkip skip{};
  std::optional<FileCommitTarget> fileTarget{};
  [[nodiscard]] CommitNodeIdentity identity() const;
  [[nodiscard]] QString display() const;
  [[nodiscard]] QString neutralDisplay() const;
};
enum class CommitPreparationIntent { RetryFailed, TraverseScope };
struct CommitRequest {
  CommitOperation operation = CommitOperation::Persist;
  CommitNode target;
  // An empty previous plan always starts discovery. For an existing plan,
  // retry failed observations or explicitly traverse the selected scope again.
  CommitPreparationIntent preparationIntent = CommitPreparationIntent::RetryFailed;
  // Optional caller-asserted root target kind (e.g. a staged file or folder);
  // when set, preparation rejects the root if the live filesystem entry type differs.
  std::optional<CommitTargetKind> expectedKind{};
};
enum class TraversalStatus { Succeeded, Failed, Skipped };
struct CommitTraversalRecord {
  CommitNode node;
  TraversalStatus status = TraversalStatus::Succeeded;
  QString error;
  QStringList errorHistory;
  int attempts = 0;
  CommitMessage message{};
};
struct CommitTraversalProgress {
  qsizetype items = 0;
  qsizetype containers = 0;
  qsizetype failed = 0;
  QString path;
  std::optional<CommitTargetKind> kind;
  bool operator==(const CommitTraversalProgress&) const = default;
};
struct CommitPlanAnalysis {
  QList<CommitNode> targets;
  qsizetype retainedContainers = 0;
};
struct CommitPlan {
  CommitRequest request;
  QList<CommitTraversalRecord> records;
  bool canceled = false;
  [[nodiscard]] CommitTraversalProgress progress() const;
  [[nodiscard]] CommitPlanAnalysis analyze() const;
  [[nodiscard]] QList<CommitNode> targets() const;
  [[nodiscard]] qsizetype retainedContainers() const;
};
using CommitPreparationProgress = std::function<void(const CommitTraversalProgress&)>;
class CommitBackend {
 public:
  virtual ~CommitBackend() = default;
  [[nodiscard]] virtual CommitPlan prepare(const CommitRequest& request, CommitPlan previous, std::stop_token stop,
                                           const CommitPreparationProgress& progress) = 0;
  [[nodiscard]] virtual CommitTargetResult execute(const CommitNode& target, CommitOperation operation) = 0;
};
// Requests and backends are owned values across asynchronous task boundaries.
struct CommitInteraction {
  std::function<void(const CommitRequest&, std::shared_ptr<CommitBackend>)> run;
};
}  // namespace uwf::app

Q_DECLARE_METATYPE(uwf::app::FileCommitTarget)
Q_DECLARE_METATYPE(std::optional<uwf::app::FileCommitTarget>)
Q_DECLARE_METATYPE(uwf::app::CommitTargetKind)
Q_DECLARE_METATYPE(std::optional<uwf::app::CommitTargetKind>)
