// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <string>
#include <string_view>

namespace uwf::windows {
enum class DiagnosticDirectory { CrashDumps, ServiceLogs };
[[nodiscard]] std::wstring protectedDiagnosticDirectory(DiagnosticDirectory directory) noexcept;
// Test seam and shared implementation for securing a diagnostic subtree under an explicit base directory.
[[nodiscard]] std::wstring protectedDiagnosticDirectoryAt(std::wstring_view baseDirectory, DiagnosticDirectory directory) noexcept;
}  // namespace uwf::windows
