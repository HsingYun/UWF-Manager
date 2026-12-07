// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QString>
#include <cstdint>
#include <string>
#include <vector>

namespace uwf::app {

enum class RegistryValueType : uint32_t {
  None = 0,
  String = 1,
  ExpandString = 2,
  Binary = 3,
  Dword = 4,
  DwordBigEndian = 5,
  Link = 6,
  MultiString = 7,
  ResourceList = 8,
  FullResourceDescriptor = 9,
  ResourceRequirementsList = 10,
  Qword = 11,
};

struct FormattedRegistryValue {
  enum class Kind { Text, Empty, ValueNotSet };
  Kind kind = Kind::Text;
  QString text;
};

// Return the Win32 constant name, or UNKNOWN(number); identifiers are not localized.
[[nodiscard]] std::string valueTypeName(uint32_t type);

// Decode raw Win32 registry bytes into a bounded display preview without UI strings.
[[nodiscard]] FormattedRegistryValue formatRegistryValuePreview(uint32_t type, const std::vector<uint8_t>& data, int maxChars = 200);

}  // namespace uwf::app
