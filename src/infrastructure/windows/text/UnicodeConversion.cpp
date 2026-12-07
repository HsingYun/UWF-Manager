// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/text/UnicodeConversion.h"

#include <windows.h>

#include <cstring>
#include <limits>
#include <stdexcept>

#include "foundation/text/Utf8.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"

namespace uwf::windows {

static_assert(sizeof(wchar_t) == sizeof(char16_t) && alignof(wchar_t) == alignof(char16_t));

std::wstring utf8ToWide(std::string_view utf8) {
  if (utf8.empty()) return {};
  if (utf8.size() > static_cast<size_t>(std::numeric_limits<int>::max())) throw std::length_error("UTF-8 input is too large to convert");
  const auto converted = uwf::utf8ToUtf16(utf8);
  if (!converted) throw WindowsSystemError(ERROR_NO_UNICODE_TRANSLATION, "convert UTF-8 to UTF-16");
  std::wstring out(converted->size(), L'\0');
  std::memcpy(out.data(), converted->data(), converted->size() * sizeof(wchar_t));
  return out;
}

std::string wideToUtf8(std::wstring_view wide) {
  if (wide.empty()) return {};
  if (wide.size() > static_cast<size_t>(std::numeric_limits<int>::max())) throw std::length_error("UTF-16 input is too large to convert");
  std::u16string units(wide.size(), u'\0');
  std::memcpy(units.data(), wide.data(), wide.size() * sizeof(char16_t));
  auto converted = uwf::utf16ToUtf8(units);
  if (!converted) throw WindowsSystemError(ERROR_NO_UNICODE_TRANSLATION, "convert UTF-16 to UTF-8");
  return std::move(*converted);
}

std::string wideToUtf8(const wchar_t* wide) {
  if (!wide) return {};
  return wideToUtf8(std::wstring_view(wide));
}

}  // namespace uwf::windows
