// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <windows.h>

#include <optional>
#include <vector>

#include "infrastructure/windows/resources/UniqueHandle.h"

namespace uwf::windows {

// Verify that a primary or impersonation token is unrestricted, elevated, and
// holds an enabled non-deny BUILTIN\Administrators group SID.
[[nodiscard]] bool isTokenElevatedAdministrator(HANDLE token) noexcept;

// Same check for the current process; throws WindowsSystemError if the token
// cannot be opened or queried.
[[nodiscard]] bool isCurrentProcessElevatedAdministrator();

// Non-throwing variant for capability/diagnostic probes.
[[nodiscard]] bool isCurrentProcessElevatedAdministratorNoThrow() noexcept;

// Process-lifetime cached non-throwing check (UI elevation spawns a new process).
[[nodiscard]] bool isCurrentProcessElevatedAdministratorCached() noexcept;

// Query a variable-length token information buffer; returns ERROR_SUCCESS on success.
[[nodiscard]] DWORD queryTokenBuffer(HANDLE token, TOKEN_INFORMATION_CLASS kind, std::vector<BYTE>& out) noexcept;

// Query whether the supplied token is elevated (TokenElevation != 0).
[[nodiscard]] std::optional<bool> isTokenElevated(HANDLE token) noexcept;

// Return the mandatory integrity RID of the supplied token, or std::nullopt.
[[nodiscard]] std::optional<DWORD> tokenIntegrityRid(HANDLE token) noexcept;

// Return a raw buffer holding TOKEN_USER for the supplied token, or empty on error.
[[nodiscard]] std::vector<BYTE> tokenUserBuffer(HANDLE token) noexcept;

// Check whether the supplied token belongs to NT AUTHORITY\SYSTEM.
[[nodiscard]] bool isLocalSystemToken(HANDLE token) noexcept;

// Check whether the current process token holds the named privilege (not removed).
// Throws WindowsSystemError on token/lookup failure or malformed privilege buffer.
[[nodiscard]] bool hasCurrentProcessPrivilege(const wchar_t* privilegeName);

// Restore the original token privileges when the native operation finishes.
class ScopedPrivilege final {
 public:
  explicit ScopedPrivilege(const wchar_t* privilegeName);
  ~ScopedPrivilege() noexcept;

  ScopedPrivilege(const ScopedPrivilege&) = delete;
  ScopedPrivilege& operator=(const ScopedPrivilege&) = delete;

 private:
  LUID m_luid{};
  bool m_acquired = false;
};

}  // namespace uwf::windows
