// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/errors/WindowsSystemError.h"

#include <windows.h>

#include <string>
#include <string_view>

#include "foundation/text/StringUtil.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows {
std::string windowsErrorMessage(const std::uint32_t code) {
  LocalMemory<wchar_t> raw;
  const DWORD count = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                                     reinterpret_cast<wchar_t*>(raw.put()), 0, nullptr);
  if (count == 0 || !raw.get()) return "Windows error " + std::to_string(code);
  try {
    std::string utf8 = trim(wideToUtf8(std::wstring_view(raw.get(), static_cast<std::size_t>(count))));
    return utf8.empty() ? "Windows error " + std::to_string(code) : utf8;
  } catch (...) {
    return "Windows error " + std::to_string(code);
  }
}

[[noreturn]] void throwLastWindowsError(const std::string_view operation) { throw WindowsSystemError(GetLastError(), operation); }

WindowsSystemError::WindowsSystemError(const std::uint32_t code, const std::string_view operation)
    : std::system_error(static_cast<int>(code), std::system_category()), m_message(operation) {
  if (!m_message.empty()) m_message += ": ";
  m_message += windowsErrorMessage(code);
}
const char* WindowsSystemError::what() const noexcept { return m_message.c_str(); }
}  // namespace uwf::windows
