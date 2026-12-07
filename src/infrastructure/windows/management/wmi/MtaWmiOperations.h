// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <memory>

#include "infrastructure/windows/management/wmi/WmiOperations.h"

namespace uwf::windows {
class MtaExecutor;
namespace wmi {
using MtaExecutorProvider = std::function<std::shared_ptr<MtaExecutor>()>;
// Resolve a worker-local session in the MTA for each synchronous WMI call.
// Only plain values cross the apartment boundary. An optional lazily resolved
// executor isolates unbounded single-dispatch reads from short management calls.
[[nodiscard]] std::shared_ptr<WmiOperations> mtaWmiOperations(std::function<WmiOperations&()> session, std::shared_ptr<MtaExecutor> executor,
                                                              MtaExecutorProvider singleDispatchExecutor = {});
}  // namespace wmi
}  // namespace uwf::windows
