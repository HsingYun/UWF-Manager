// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "composition/service/EnhancedModeServiceComposition.h"

#include <exception>
#include <stop_token>
#include <system_error>

#include "application/staging/execution/FileStagingTask.h"
#include "application/uwf/adapters/UwfMaintenanceRepositoryFactory.h"
#include "composition/uwf/SystemUwf.h"
#include "foundation/logging/Log.h"
#include "infrastructure/windows/commit/WindowsCommitTraversalSource.h"
#include "infrastructure/windows/service/EnhancedModeServiceRuntime.h"
#include "infrastructure/windows/staging/RegistryFileStagingStore.h"

namespace uwf::composition {
namespace {

app::FileStagingCommitResult commitStagedFiles(const std::stop_token stopToken) {
  try {
    if (stopToken.stop_requested()) throw std::system_error(std::make_error_code(std::errc::operation_canceled));

    windows::RegistryFileStagingStore store;
    const auto entries = store.load();
    if (entries.isEmpty()) return {};

    const auto system = createSystemUwf({stopToken, nullptr, compat::RefreshScope::CommitRuntime});
    app::FileStagingCommitter committer(app::uwfMaintenanceRepository(system), windows::systemCommitTraversalSource());
    return app::FileStagingTask::run(committer, entries, stopToken);
  } catch (const std::exception& error) {
    UWF_LOG_E("service") << "enhanced mode staged commit failed: error=" << error.what();
    throw;
  } catch (...) {
    UWF_LOG_E("service") << "enhanced mode staged commit failed: error=non-standard-exception";
    throw;
  }
}

}  // namespace

int runEnhancedModeService() { return windows::runEnhancedModeService(commitStagedFiles); }

}  // namespace uwf::composition
