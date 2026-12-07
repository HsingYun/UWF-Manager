// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QList>
#include <map>
#include <memory>
#include <stop_token>
#include <string>
#include <vector>

#include "application/configuration/editing/ConfigurationEditSessionState.h"
#include "application/staging/editing/FileStagingConflictPolicy.h"

namespace uwf::app {
class ConfigurationImporter final {
 public:
  struct ResolvedDrive {
    std::string driveLetter;
    std::string error;
  };
  struct PreparedBatch {
    std::map<std::string, ResolvedDrive> resolvedDrives;
    std::vector<FileStagingConflictPolicy::PrecheckCache> volumeConflicts;
  };
  [[nodiscard]] static ImportOperation prepare(const std::shared_ptr<ConfigurationEditSession::State>& state);
  [[nodiscard]] static ImportReport apply(ConfigurationEditSession& session, const std::shared_ptr<ConfigurationEditSession::State>& state,
                                          const QList<UwfmgrCommand>& commands, const PreparedBatch& prepared);
  [[nodiscard]] static QList<ImportResult> evaluate(const std::shared_ptr<ConfigurationEditSession::State>& state, const QList<UwfmgrCommand>& commands,
                                                    const PreparedBatch& prepared, std::stop_token stop = {});
};
}  // namespace uwf::app
