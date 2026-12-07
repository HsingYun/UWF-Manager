// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "foundation/text/ObjectNameComparison.h"

#include <Windows.h>

#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>

namespace uwf {
namespace {
static_assert(sizeof(wchar_t) == sizeof(char16_t));
constexpr std::size_t kStackBufferChars = 256;

const wchar_t* copyToWide(const std::u16string_view text, std::array<wchar_t, kStackBufferChars>& stackBuffer, std::wstring& heapBuffer) {
  if (text.empty()) return L"";
  if (text.size() <= stackBuffer.size()) {
    std::memcpy(stackBuffer.data(), text.data(), text.size() * sizeof(wchar_t));
    return stackBuffer.data();
  }
  heapBuffer.resize(text.size());
  std::memcpy(heapBuffer.data(), text.data(), text.size() * sizeof(wchar_t));
  return heapBuffer.data();
}
}  // namespace

int compareObjectNames(const std::u16string_view left, const std::u16string_view right) {
  if (left.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) || right.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
    throw std::length_error("The object name is too long for an ordinal comparison");
  std::array<wchar_t, kStackBufferChars> leftStack{};
  std::array<wchar_t, kStackBufferChars> rightStack{};
  std::wstring leftHeap;
  std::wstring rightHeap;
  const wchar_t* leftText = copyToWide(left, leftStack, leftHeap);
  const wchar_t* rightText = copyToWide(right, rightStack, rightHeap);
  const auto result = CompareStringOrdinal(leftText, static_cast<int>(left.size()), rightText, static_cast<int>(right.size()), TRUE);
  if (!result) throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Object name comparison failed");
  return result - CSTR_EQUAL;
}
}  // namespace uwf
