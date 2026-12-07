// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/security/TokenSecurity.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>

#include "infrastructure/windows/errors/WindowsSystemError.h"

namespace uwf::windows {

namespace {

DWORD readTokenInformationBuffer(const HANDLE token, const TOKEN_INFORMATION_CLASS kind, std::vector<BYTE>& out) noexcept {
  DWORD bytes = 0;
  if (!GetTokenInformation(token, kind, nullptr, 0, &bytes)) {
    const DWORD sizeError = GetLastError();
    if (sizeError != ERROR_INSUFFICIENT_BUFFER) return sizeError == ERROR_SUCCESS ? ERROR_INVALID_DATA : sizeError;
  }
  if (bytes == 0) return ERROR_INVALID_DATA;
  try {
    out.assign(bytes, 0);
  } catch (...) {
    return ERROR_OUTOFMEMORY;
  }
  DWORD returned = 0;
  if (!GetTokenInformation(token, kind, out.data(), bytes, &returned) || returned == 0) {
    const DWORD readError = GetLastError();
    out.clear();
    return readError == ERROR_SUCCESS ? ERROR_INVALID_DATA : readError;
  }
  if (returned < out.size()) out.resize(returned);
  return ERROR_SUCCESS;
}

bool elevatedAdministrator(const HANDLE token) {
  if (!token || token == INVALID_HANDLE_VALUE) return false;
  if (IsTokenRestricted(token) != FALSE) return false;

  TOKEN_ELEVATION elevation{};
  DWORD bytes = static_cast<DWORD>(sizeof(elevation));
  if (!GetTokenInformation(token, TokenElevation, &elevation, static_cast<DWORD>(sizeof(elevation)), &bytes)) {
    throw WindowsSystemError(GetLastError(), "read token elevation state");
  }
  if (elevation.TokenIsElevated == 0) return false;

  // Callers may supply primary tokens where CheckTokenMembership requires an
  // impersonation token; inspect TokenGroups directly with strict bounds checks.
  std::vector<BYTE> groupBuffer;
  if (const DWORD groupError = readTokenInformationBuffer(token, TokenGroups, groupBuffer); groupError != ERROR_SUCCESS) {
    throw WindowsSystemError(groupError, "read token groups");
  }
  constexpr std::size_t kGroupsHeaderSize = offsetof(TOKEN_GROUPS, Groups);
  if (groupBuffer.size() < kGroupsHeaderSize) return false;

  const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(groupBuffer.data());
  const std::size_t maxGroups = (groupBuffer.size() - kGroupsHeaderSize) / sizeof(SID_AND_ATTRIBUTES);
  if (groups->GroupCount > maxGroups) return false;
  for (DWORD index = 0; index < groups->GroupCount; ++index) {
    const auto& group = groups->Groups[index];
    const bool enabled = (group.Attributes & SE_GROUP_ENABLED) != 0;
    const bool denyOnly = (group.Attributes & SE_GROUP_USE_FOR_DENY_ONLY) != 0;
    if (enabled && !denyOnly && group.Sid && IsValidSid(group.Sid) && IsWellKnownSid(group.Sid, WinBuiltinAdministratorsSid) != FALSE) return true;
  }
  return false;
}

struct PrivilegeRef {
  std::size_t count = 0;
  TOKEN_PRIVILEGES previous{};
};

struct PrivilegeTable {
  std::mutex mutex;
  std::map<std::uint64_t, PrivilegeRef> active;
};

PrivilegeTable& privilegeTable() {
  static auto* table = new PrivilegeTable();
  return *table;
}

std::uint64_t luidKey(const LUID luid) noexcept {
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(luid.HighPart)) << 32U) | static_cast<std::uint64_t>(luid.LowPart);
}

}  // namespace

bool isTokenElevatedAdministrator(const HANDLE token) noexcept {
  try {
    return elevatedAdministrator(token);
  } catch (...) {
    return false;
  }
}

bool isCurrentProcessElevatedAdministrator() {
  HANDLE rawToken = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) {
    throw WindowsSystemError(GetLastError(), "open current process token");
  }
  const UniqueHandle token(rawToken);
  return elevatedAdministrator(token.get());
}

bool isCurrentProcessElevatedAdministratorNoThrow() noexcept {
  try {
    return isCurrentProcessElevatedAdministrator();
  } catch (...) {
    return false;
  }
}

bool isCurrentProcessElevatedAdministratorCached() noexcept {
  // UI elevation launches a new process, so this observation is cached.
  static const bool cached = isCurrentProcessElevatedAdministratorNoThrow();
  return cached;
}

std::optional<DWORD> tokenIntegrityRid(const HANDLE token) noexcept {
  if (!token || token == INVALID_HANDLE_VALUE) return std::nullopt;
  std::vector<BYTE> buffer;
  if (readTokenInformationBuffer(token, TokenIntegrityLevel, buffer) != ERROR_SUCCESS || buffer.size() < sizeof(TOKEN_MANDATORY_LABEL)) return std::nullopt;
  const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data());
  if (!label->Label.Sid || !IsValidSid(label->Label.Sid)) return std::nullopt;
  const UCHAR count = *GetSidSubAuthorityCount(label->Label.Sid);
  if (count == 0) return std::nullopt;
  return *GetSidSubAuthority(label->Label.Sid, static_cast<DWORD>(count - 1));
}

std::vector<BYTE> tokenUserBuffer(const HANDLE token) noexcept {
  std::vector<BYTE> buffer;
  if (!token || token == INVALID_HANDLE_VALUE) return buffer;
  if (readTokenInformationBuffer(token, TokenUser, buffer) != ERROR_SUCCESS || buffer.size() < sizeof(TOKEN_USER)) {
    buffer.clear();
  }
  return buffer;
}

bool isLocalSystemToken(const HANDLE token) noexcept {
  const auto user = tokenUserBuffer(token);
  if (user.size() < sizeof(TOKEN_USER)) return false;
  const auto* tokenUser = reinterpret_cast<const TOKEN_USER*>(user.data());
  if (!tokenUser->User.Sid || !IsValidSid(tokenUser->User.Sid)) return false;

  return IsWellKnownSid(tokenUser->User.Sid, WinLocalSystemSid) != FALSE;
}

DWORD queryTokenBuffer(const HANDLE token, const TOKEN_INFORMATION_CLASS kind, std::vector<BYTE>& out) noexcept {
  if (!token || token == INVALID_HANDLE_VALUE) {
    out.clear();
    return ERROR_INVALID_HANDLE;
  }
  return readTokenInformationBuffer(token, kind, out);
}

std::optional<bool> isTokenElevated(const HANDLE token) noexcept {
  if (!token || token == INVALID_HANDLE_VALUE) return std::nullopt;
  TOKEN_ELEVATION elevation{};
  DWORD bytes = sizeof(elevation);
  if (!GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &bytes)) return std::nullopt;
  return elevation.TokenIsElevated != 0;
}

bool hasCurrentProcessPrivilege(const wchar_t* privilegeName) {
  LUID target{};
  if (!LookupPrivilegeValueW(nullptr, privilegeName, &target)) throw WindowsSystemError(GetLastError(), "resolve Windows privilege LUID");
  HANDLE rawToken = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) throw WindowsSystemError(GetLastError(), "open current process token");
  const UniqueHandle token(rawToken);
  std::vector<BYTE> buffer;
  if (const DWORD error = readTokenInformationBuffer(token.get(), TokenPrivileges, buffer); error != ERROR_SUCCESS)
    throw WindowsSystemError(error, "read process token privileges");
  constexpr std::size_t kHeaderBytes = offsetof(TOKEN_PRIVILEGES, Privileges);
  if (buffer.size() < kHeaderBytes) throw WindowsSystemError(ERROR_INVALID_DATA, "The token privilege list has an invalid size");
  DWORD count = 0;
  std::memcpy(&count, buffer.data(), sizeof(count));
  if (count > (buffer.size() - kHeaderBytes) / sizeof(LUID_AND_ATTRIBUTES))
    throw WindowsSystemError(ERROR_INVALID_DATA, "The token privilege count exceeds the returned list");
  for (DWORD index = 0; index < count; ++index) {
    LUID_AND_ATTRIBUTES privilege{};
    std::memcpy(&privilege, buffer.data() + kHeaderBytes + index * sizeof(privilege), sizeof(privilege));
    if (privilege.Luid.LowPart == target.LowPart && privilege.Luid.HighPart == target.HighPart) return (privilege.Attributes & SE_PRIVILEGE_REMOVED) == 0;
  }
  return false;
}

ScopedPrivilege::ScopedPrivilege(const wchar_t* privilegeName) {
  if (!LookupPrivilegeValueW(nullptr, privilegeName, &m_luid)) {
    throw WindowsSystemError(GetLastError(), "resolve Windows privilege LUID");
  }
  auto& table = privilegeTable();
  std::scoped_lock lock(table.mutex);
  const auto key = luidKey(m_luid);
  if (const auto existing = table.active.find(key); existing != table.active.end()) {
    ++existing->second.count;
    m_acquired = true;
    return;
  }
  HANDLE rawToken = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &rawToken)) {
    throw WindowsSystemError(GetLastError(), "open process token for privilege adjustment");
  }
  const UniqueHandle token(rawToken);
  TOKEN_PRIVILEGES requested{};
  requested.PrivilegeCount = 1;
  requested.Privileges[0].Luid = m_luid;
  requested.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  PrivilegeRef entry;
  entry.count = 1;
  SetLastError(ERROR_SUCCESS);
  DWORD returned = 0;
  if (!AdjustTokenPrivileges(token.get(), FALSE, &requested, sizeof(entry.previous), &entry.previous, &returned) || GetLastError() != ERROR_SUCCESS) {
    throw WindowsSystemError(GetLastError(), "enable process privilege");
  }
  table.active.emplace(key, entry);
  m_acquired = true;
}

ScopedPrivilege::~ScopedPrivilege() noexcept {
  if (!m_acquired) return;
  auto& table = privilegeTable();
  std::scoped_lock lock(table.mutex);
  const auto existing = table.active.find(luidKey(m_luid));
  if (existing == table.active.end()) return;
  if (--existing->second.count != 0) return;
  const TOKEN_PRIVILEGES previous = existing->second.previous;
  table.active.erase(existing);
  if (previous.PrivilegeCount == 0) return;
  HANDLE rawToken = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &rawToken)) return;
  const UniqueHandle token(rawToken);
  auto restored = previous;
  (void)AdjustTokenPrivileges(token.get(), FALSE, &restored, 0, nullptr, nullptr);
}

}  // namespace uwf::windows
