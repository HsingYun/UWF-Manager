// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "foundation/text/Utf8.h"

#include <cstddef>
#include <cstdint>

namespace uwf {
namespace {
std::optional<std::uint32_t> decodeUtf8Scalar(const std::string_view text, std::size_t& offset) noexcept {
  const auto first = static_cast<unsigned char>(text[offset++]);
  if (first < 0x80) return first;
  std::uint32_t scalar;
  std::uint32_t minimum;
  std::size_t remaining;
  if (first >= 0xc2 && first <= 0xdf) {
    scalar = first & 0x1f;
    minimum = 0x80;
    remaining = 1;
  } else if (first >= 0xe0 && first <= 0xef) {
    scalar = first & 0x0f;
    minimum = 0x800;
    remaining = 2;
  } else if (first >= 0xf0 && first <= 0xf4) {
    scalar = first & 0x07;
    minimum = 0x10000;
    remaining = 3;
  } else {
    return std::nullopt;
  }
  if (text.size() - offset < remaining) return std::nullopt;
  for (std::size_t index = 0; index < remaining; ++index) {
    const auto next = static_cast<unsigned char>(text[offset++]);
    if ((next & 0xc0) != 0x80) return std::nullopt;
    scalar = (scalar << 6) | (next & 0x3f);
  }
  if (scalar < minimum || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)) return std::nullopt;
  return scalar;
}
}  // namespace

bool isValidUtf16(const std::u16string_view text) noexcept {
  for (std::size_t index = 0; index < text.size(); ++index) {
    const auto unit = text[index];
    if (unit >= 0xd800 && unit <= 0xdbff) {
      if (++index == text.size() || text[index] < 0xdc00 || text[index] > 0xdfff) return false;
    } else if (unit >= 0xdc00 && unit <= 0xdfff) {
      return false;
    }
  }
  return true;
}

bool isValidUtf8(const std::string_view text) noexcept {
  for (std::size_t offset = 0; offset < text.size();) {
    if (!decodeUtf8Scalar(text, offset)) return false;
  }
  return true;
}

std::optional<std::u16string> utf8ToUtf16(const std::string_view text) {
  std::u16string result;
  result.reserve(text.size());
  for (std::size_t offset = 0; offset < text.size();) {
    const auto decoded = decodeUtf8Scalar(text, offset);
    if (!decoded) return std::nullopt;
    std::uint32_t scalar = *decoded;
    if (scalar <= 0xffff) {
      result.push_back(static_cast<char16_t>(scalar));
    } else {
      scalar -= 0x10000;
      result.push_back(static_cast<char16_t>(0xd800 + (scalar >> 10)));
      result.push_back(static_cast<char16_t>(0xdc00 + (scalar & 0x3ff)));
    }
  }
  return result;
}

std::optional<std::string> utf16ToUtf8(const std::u16string_view text) {
  if (!isValidUtf16(text)) return std::nullopt;
  std::string result;
  result.reserve(text.size());
  const auto append = [&](const std::uint32_t byte) { result.push_back(static_cast<char>(static_cast<unsigned char>(byte))); };
  for (std::size_t index = 0; index < text.size(); ++index) {
    std::uint32_t scalar = text[index];
    if (scalar >= 0xd800 && scalar <= 0xdbff) {
      const auto low = static_cast<std::uint32_t>(text[++index]);
      scalar = 0x10000u + ((scalar - 0xd800u) << 10) + low - 0xdc00u;
    }
    if (scalar < 0x80) {
      append(scalar);
    } else if (scalar < 0x800) {
      append(0xc0u | (scalar >> 6));
      append(0x80u | (scalar & 0x3fu));
    } else if (scalar < 0x10000) {
      append(0xe0u | (scalar >> 12));
      append(0x80u | ((scalar >> 6) & 0x3fu));
      append(0x80u | (scalar & 0x3fu));
    } else {
      append(0xf0u | (scalar >> 18));
      append(0x80u | ((scalar >> 12) & 0x3fu));
      append(0x80u | ((scalar >> 6) & 0x3fu));
      append(0x80u | (scalar & 0x3fu));
    }
  }
  return result;
}

std::string truncateUtf8(const std::string_view text, const std::size_t maxBytes, std::string_view suffix) {
  if (text.size() <= maxBytes) return std::string(text);
  if (suffix.size() > maxBytes) suffix = {};
  auto prefixSize = maxBytes - suffix.size();
  while (prefixSize > 0 && (static_cast<unsigned char>(text[prefixSize]) & 0xc0u) == 0x80u) --prefixSize;
  std::string result(text.substr(0, prefixSize));
  result.append(suffix);
  return result;
}
}  // namespace uwf
