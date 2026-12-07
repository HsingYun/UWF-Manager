// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

// Dispatches commit intents and scopes activity to the workflow.
// Each asynchronous operation owns its request and prepared backend.

#include <QString>
#include <functional>
#include <memory>
#include <optional>

#include "application/commit/CommitWorkflow.h"

namespace uwf::presentation {

class CommitDispatcher {
 public:
  using ActivityChanged = std::function<void(bool)>;
  explicit CommitDispatcher(std::unique_ptr<app::CommitWorkflow> workflow, ActivityChanged activityChanged = {});

  void commitFilePath(const QString& path, std::optional<app::FileCommitTarget> fileTarget = {}, std::optional<app::CommitTargetKind> expectedKind = {});
  void commitFileDeletionPath(const QString& path, std::optional<app::FileCommitTarget> fileTarget = {},
                              std::optional<app::CommitTargetKind> expectedKind = {});
  // nullopt selects a key; a present empty name selects its default value.
  void commitRegistryKey(const QString& key, const std::optional<QString>& valueName);
  void commitRegistryDeletionKey(const QString& key, const std::optional<QString>& valueName);

 private:
  void dispatch(const QString& target, const std::function<void()>& action);
  ActivityChanged m_activityChanged;
  bool m_active = false;
  std::unique_ptr<app::CommitWorkflow> m_workflow;
};

}  // namespace uwf::presentation
