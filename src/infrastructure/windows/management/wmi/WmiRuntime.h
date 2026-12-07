// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "infrastructure/windows/management/wmi/WmiOperations.h"

namespace uwf::windows::wmi {

// Each thread owns two fixed-namespace sessions and a COM apartment lease.
// First access initializes them; TLS destruction releases them. Explicit
// shutdown permanently retires the thread's context, so later access throws.
WmiOperations& embeddedWmiSession();
WmiOperations& cimv2WmiSession();

// Thread owners release their context after clients finish and before leaving the COM apartment.
void initializeWmiRuntime();
void shutdownWmiRuntime() noexcept;

}  // namespace uwf::windows::wmi
