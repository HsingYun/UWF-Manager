// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <string>
#include <string_view>

namespace uwf::windows {

// Canonicalize a service executable path through its opened handle and verify
// fixed-drive residency, absence of untrusted reparse points, and administrator-
// only ownership/DACLs on the binary and every ancestor directory.
[[nodiscard]] std::wstring validateServiceExecutablePathSecurity(std::wstring_view executablePath);

}  // namespace uwf::windows
