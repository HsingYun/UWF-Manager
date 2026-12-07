// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "domain/uwf/model/TargetValidation.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>

#include "foundation/paths/RegistryPath.h"
#include "foundation/text/StringUtil.h"

namespace uwf::core {

FileExclusionError fileExclusionError(std::u16string_view path) {
  if (path.find(u'\0') != std::u16string_view::npos) return FileExclusionError::EmbeddedNull;
  constexpr std::u16string_view extendedPrefix = uR"(\\?\)";
  constexpr std::size_t ordinaryLimit = 260;
  constexpr std::size_t extendedLimit = 32767;
  const bool extended = path.starts_with(extendedPrefix);
  if (extended) path.remove_prefix(extendedPrefix.size());
  if (path.empty()) return FileExclusionError::Empty;
  constexpr std::u16string_view forbidden = u"<>:\"/|?*";
  for (std::size_t index = 0; index < path.size(); ++index) {
    if (path[index] < u'\x1f' || forbidden.find(path[index]) != std::u16string_view::npos) return FileExclusionError::InvalidCharacter;
    if (index >= (extended ? extendedLimit : ordinaryLimit)) return FileExclusionError::TooLong;
  }
  return FileExclusionError::None;
}

RegistryExclusionError registryExclusionError(const std::u16string_view key) {
  if (key.find(u'\0') != std::u16string_view::npos) return RegistryExclusionError::EmbeddedNull;
  const auto expanded = regkey::expandHive(key);
  constexpr std::u16string_view prefix = u"HKEY_LOCAL_MACHINE\\";
  if (expanded.size() < prefix.size() || !equalAsciiInsensitive(std::u16string_view(expanded).substr(0, prefix.size()), prefix))
    return RegistryExclusionError::MachineSubkeyRequired;
  const auto relative = std::u16string_view(expanded).substr(prefix.size());
  constexpr std::size_t componentLimit = 255;
  constexpr std::size_t componentCountLimit = 512;
  std::size_t components = 0;
  for (std::size_t offset = 0; offset < relative.size();) {
    if (relative[offset] == u'\\') {
      ++offset;
      continue;
    }
    const auto separator = relative.find(u'\\', offset);
    const auto end = separator == std::u16string_view::npos ? relative.size() : separator;
    if (end - offset > componentLimit) return RegistryExclusionError::ComponentTooLong;
    if (++components > componentCountLimit) return RegistryExclusionError::TooManyComponents;
    offset = end;
  }
  if (components == 0) return RegistryExclusionError::MachineSubkeyRequired;
  for (const auto reserved : kReservedRegistryExclusionKeys) {
    const std::u16string name(reserved.begin(), reserved.end());
    if (equalAsciiInsensitive(expanded, name)) return RegistryExclusionError::Reserved;
  }
  return RegistryExclusionError::None;
}

bool preservesRegistryCommitTarget(const std::string_view key) {
  const auto separator = key.find('\\');
  if (separator == std::string_view::npos) return true;
  const auto hive = key.substr(0, separator);
  if (!equalAsciiInsensitive(hive, "HKLM") && !equalAsciiInsensitive(hive, "HKEY_LOCAL_MACHINE")) return true;
  constexpr std::string_view marker = "SYSTEM\\CurrentControlSet";
  const auto relative = key.substr(separator + 1);
  return relative.size() <= marker.size() || !equalAsciiInsensitive(relative.substr(0, marker.size()), marker) || relative[marker.size()] == '\\';
}

bool isRegistryCommitTargetAllowed(const std::string& key, const bool valueOperation) {
  const auto separator = key.find('\\');
  auto hive = toUpperAscii(key.substr(0, separator));
  const auto name =
      std::ranges::find_if(regkey::kRegistryHiveNames, [&](const auto& candidate) { return hive == candidate.longForm || hive == candidate.shortForm; });
  if (name == std::end(regkey::kRegistryHiveNames)) return false;
  hive = name->longForm;
  if (valueOperation) return hive == "HKEY_LOCAL_MACHINE";

  auto relative = separator == std::string::npos ? std::string{} : key.substr(separator + 1);
  if (!relative.empty() && relative.back() == '\\') relative.pop_back();
  if (relative.empty()) return false;
  if (hive != "HKEY_LOCAL_MACHINE") return true;
  constexpr std::array<std::string_view, 5> reserved{"SYSTEM", "SOFTWARE", "SAM", "SECURITY", "COMPONENTS"};
  // Argument validation enforces HKLM only for value operations; whole-key
  // deletion rejects bare hive roots and HKLM reserved key prefixes here, then
  // checks exclusions and overlay protection before the registry filter rejects
  // non-HKLM hives.
  return std::ranges::none_of(reserved, [&](const auto target) { return equalAsciiInsensitive(relative, target.substr(0, relative.size())); });
}

}  // namespace uwf::core
