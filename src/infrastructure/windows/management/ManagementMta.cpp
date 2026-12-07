// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/management/ManagementMta.h"

#include <algorithm>
#include <mutex>
#include <thread>

#include "infrastructure/windows/management/wmi/WmiRuntime.h"

namespace uwf::windows {
namespace {
struct ManagementMtaState {
  std::mutex mutex;
  std::shared_ptr<MtaExecutor> executor;
  std::shared_ptr<MtaExecutor> longRunningExecutor;
  bool retired = false;
};

ManagementMtaState& managementMtaState() {
  static auto* state = new ManagementMtaState();
  return *state;
}
}  // namespace

std::shared_ptr<MtaExecutor> managementMtaExecutor() {
  // Bound permanent COM MTA workers: each thread owns cached WMI connections
  // per namespace, and at most a few management operations ever overlap.
  constexpr unsigned minimumWorkers = 2;
  constexpr unsigned maximumWorkers = 4;
  auto& state = managementMtaState();
  std::scoped_lock lock(state.mutex);
  if (state.retired) throw std::runtime_error("Windows management MTA executor has already shut down");
  if (!state.executor) {
    const unsigned workers = std::clamp(std::thread::hardware_concurrency(), minimumWorkers, maximumWorkers);
    state.executor = std::make_shared<MtaExecutor>(workers, &wmi::shutdownWmiRuntime);
  }
  return state.executor;
}

std::shared_ptr<MtaExecutor> longRunningManagementMtaExecutor() {
  // Keep unbounded single-dispatch reads (such as overlay file enumeration)
  // off the shared control/polling pool while allowing concurrent multi-volume reads.
  constexpr unsigned minimumWorkers = 1;
  constexpr unsigned maximumWorkers = 2;
  auto& state = managementMtaState();
  std::scoped_lock lock(state.mutex);
  if (state.retired) throw std::runtime_error("Windows management MTA executor has already shut down");
  if (!state.longRunningExecutor) {
    const unsigned workers = std::clamp(std::thread::hardware_concurrency(), minimumWorkers, maximumWorkers);
    state.longRunningExecutor = std::make_shared<MtaExecutor>(workers, &wmi::shutdownWmiRuntime);
  }
  return state.longRunningExecutor;
}

void shutdownManagementMta() noexcept {
  std::shared_ptr<MtaExecutor> released;
  std::shared_ptr<MtaExecutor> releasedLongRunning;
  {
    auto& state = managementMtaState();
    std::scoped_lock lock(state.mutex);
    state.retired = true;
    released = std::move(state.executor);
    releasedLongRunning = std::move(state.longRunningExecutor);
  }
  releasedLongRunning.reset();
  released.reset();
}
}  // namespace uwf::windows
