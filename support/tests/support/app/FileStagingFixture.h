// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "application/staging/execution/FileStagingCommitter.h"

namespace uwf::test::application {
inline app::FileStagingCommitResult completeFileStaging(app::FileStagingCommitter& committer, const QList<app::FileStagingEntry>& entries) {
  auto stagingPlan = committer.plan(entries);
  auto operation = committer.revalidate(stagingPlan);
  while (!operation.finished()) static_cast<void>(operation.advance());
  return operation.result();
}

}  // namespace uwf::test::application
