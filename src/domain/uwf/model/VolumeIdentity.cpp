// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "domain/uwf/model/VolumeIdentity.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "foundation/text/StringUtil.h"

namespace uwf::core {

std::string normalizeVolumeId(std::string value) {
  while (!value.empty() && (value.back() == '\\' || value.back() == '/')) value.pop_back();
  if (value.starts_with("\\\\?\\")) value.erase(0, 4);
  value = toLowerAscii(std::move(value));
  if (value.starts_with("volume{") && value.ends_with('}')) return value.substr(7, value.size() - 8);
  if (value.starts_with('{') && value.ends_with('}')) return value.substr(1, value.size() - 2);
  return value;
}

std::string volumePath(const std::string& id) { return "\\\\?\\Volume{" + normalizeVolumeId(id) + "}\\"; }

std::optional<std::string> parseVolumeId(std::string_view value) {
  // GUID syntax is ASCII, so this also rejects every malformed UTF-8 byte and
  // embedded NUL without ever exposing a truncated C-string to a provider.
  if (value.starts_with("\\\\?\\")) {
    value.remove_prefix(4);
    if (!value.ends_with('\\')) return std::nullopt;
    value.remove_suffix(1);
    if (value.size() != 44) return std::nullopt;
  }
  if (value.size() == 44) {
    constexpr std::string_view prefix = "volume{";
    if (!equalAsciiInsensitive(value.substr(0, prefix.size()), prefix) || !value.ends_with('}')) return std::nullopt;
    value = value.substr(7, 36);
  } else if (value.size() == 38 && value.starts_with('{') && value.ends_with('}')) {
    value = value.substr(1, 36);
  }
  if (value.size() != 36) return std::nullopt;
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (value[i] != '-') return std::nullopt;
    } else if (!((value[i] >= '0' && value[i] <= '9') || (value[i] >= 'a' && value[i] <= 'f') || (value[i] >= 'A' && value[i] <= 'F'))) {
      return std::nullopt;
    }
  }
  return normalizeVolumeId(std::string(value));
}

}  // namespace uwf::core
