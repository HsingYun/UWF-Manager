// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "domain/uwf/contracts/Backend.h"

namespace uwf::app {
enum class UwfStateUpdate { Complete, RefreshRequired };
// Record successful primitives individually. A possibly effective write invalidates prior
// observations according to its dispatch facts. Refresh once after the operation when the
// receipts do not determine the new configuration.
UwfStateUpdate recordUwfState(compat::UwfStateFacts& state, const compat::Request& request, const compat::Response& response,
                              const compat::UwfStateFacts* dispatchFacts = nullptr);
// When a post-write refresh succeeded globally while degrading the written
// optional policy field at field level, return its observation failure so the
// write reports its missing receipt without blocking unrelated writes.
[[nodiscard]] std::optional<compat::Failure> postRefreshWriteFailure(const compat::UwfStateFacts& state, const compat::Request& request);
}  // namespace uwf::app
