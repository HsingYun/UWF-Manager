// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "infrastructure/windows/execution/MtaExecutor.h"

namespace uwf::windows {
// WMI and CSP share one MTA pool for short Windows management calls.
[[nodiscard]] std::shared_ptr<MtaExecutor> managementMtaExecutor();
// Isolated, lazily created MTA lane for unbounded single-dispatch reads so
// long-running provider calls cannot starve control or polling operations.
[[nodiscard]] std::shared_ptr<MtaExecutor> longRunningManagementMtaExecutor();
// Releases all shared management MTA pools so workers drain and join before process static teardown.
void shutdownManagementMta() noexcept;
}  // namespace uwf::windows
