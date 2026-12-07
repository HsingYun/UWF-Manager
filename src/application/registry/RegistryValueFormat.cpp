// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "application/registry/RegistryValueFormat.h"

#include <QChar>
#include <QStringView>
#include <algorithm>
#include <cstddef>
#include <format>

namespace uwf::app {
namespace {

struct DecodedUtf16Unit {
  QChar first;
  QChar second;
  int count = 1;
};

DecodedUtf16Unit readNextUtf16Le(const std::vector<uint8_t>& data, std::size_t& index, const std::size_t limit) {
  if (index + 1 >= limit) {
    index = limit;
    return {QChar(QChar::ReplacementCharacter), {}, 1};
  }
  const auto codeUnit = static_cast<char16_t>(static_cast<uint16_t>(data[index]) | (static_cast<uint16_t>(data[index + 1]) << 8));
  index += 2;
  if (QChar::isHighSurrogate(codeUnit)) {
    if (index + 1 < limit) {
      const auto low = static_cast<char16_t>(static_cast<uint16_t>(data[index]) | (static_cast<uint16_t>(data[index + 1]) << 8));
      if (QChar::isLowSurrogate(low)) {
        index += 2;
        return {QChar(codeUnit), QChar(low), 2};
      }
    }
    return {QChar(QChar::ReplacementCharacter), {}, 1};
  }
  if (QChar::isLowSurrogate(codeUnit)) return {QChar(QChar::ReplacementCharacter), {}, 1};
  return {QChar(codeUnit), {}, 1};
}

QString formatUtf16LeStringPreview(const std::vector<uint8_t>& data, const int maxChars) {
  // Trailing UTF-16 terminators are omitted without decoding the entire value.
  std::size_t limit = data.size();
  while (limit >= 2 && (limit % 2 == 0) && data[limit - 2] == 0 && data[limit - 1] == 0) limit -= 2;

  QString preview;
  preview.reserve(std::min<qsizetype>(static_cast<qsizetype>((limit + 1) / 2), maxChars + 1));
  for (std::size_t index = 0; index < limit;) {
    const auto unit = readNextUtf16Le(data, index, limit);
    if (preview.size() + unit.count > maxChars) {
      preview.append(QStringLiteral("…"));
      return preview;
    }
    preview.append(unit.first);
    if (unit.count == 2) preview.append(unit.second);
  }
  return preview;
}

QString formatMultiSzPreview(const std::vector<uint8_t>& data, const int maxChars) {
  static constexpr QStringView separator = u" · ";
  QString preview;
  preview.reserve(std::min<qsizetype>(static_cast<qsizetype>((data.size() + 1) / 2), maxChars + 1));
  bool inSegment = false;
  bool needSeparator = false;
  for (std::size_t index = 0; index < data.size();) {
    const auto unit = readNextUtf16Le(data, index, data.size());
    if (unit.count == 1 && unit.first == QChar(u'\0')) {
      if (inSegment) {
        inSegment = false;
        needSeparator = true;
      }
      continue;
    }
    if (needSeparator) {
      if (preview.size() + separator.size() > maxChars) {
        preview.append(separator.left(maxChars - preview.size()));
        preview.append(QStringLiteral("…"));
        return preview;
      }
      preview.append(separator);
      needSeparator = false;
    }
    inSegment = true;
    if (preview.size() + unit.count > maxChars) {
      preview.append(QStringLiteral("…"));
      return preview;
    }
    preview.append(unit.first);
    if (unit.count == 2) preview.append(unit.second);
  }
  return preview;
}

}  // namespace

std::string valueTypeName(const uint32_t type) {
  switch (static_cast<RegistryValueType>(type)) {
    case RegistryValueType::None:
      return "REG_NONE";
    case RegistryValueType::String:
      return "REG_SZ";
    case RegistryValueType::ExpandString:
      return "REG_EXPAND_SZ";
    case RegistryValueType::Binary:
      return "REG_BINARY";
    case RegistryValueType::Dword:
      return "REG_DWORD";
    case RegistryValueType::DwordBigEndian:
      return "REG_DWORD_BIG_ENDIAN";
    case RegistryValueType::Link:
      return "REG_LINK";
    case RegistryValueType::MultiString:
      return "REG_MULTI_SZ";
    case RegistryValueType::ResourceList:
      return "REG_RESOURCE_LIST";
    case RegistryValueType::FullResourceDescriptor:
      return "REG_FULL_RESOURCE_DESCRIPTOR";
    case RegistryValueType::ResourceRequirementsList:
      return "REG_RESOURCE_REQUIREMENTS_LIST";
    case RegistryValueType::Qword:
      return "REG_QWORD";
    default:
      return std::format("UNKNOWN({})", type);
  }
}

FormattedRegistryValue formatRegistryValuePreview(const uint32_t type, const std::vector<uint8_t>& data, const int maxChars) {
  const auto kind = static_cast<RegistryValueType>(type);
  if (data.empty()) {
    return {kind == RegistryValueType::String ? FormattedRegistryValue::Kind::ValueNotSet : FormattedRegistryValue::Kind::Empty, {}};
  }

  switch (kind) {
    case RegistryValueType::String:
    case RegistryValueType::ExpandString:
    case RegistryValueType::Link:
      return {FormattedRegistryValue::Kind::Text, formatUtf16LeStringPreview(data, maxChars)};
    case RegistryValueType::MultiString:
      return {FormattedRegistryValue::Kind::Text, formatMultiSzPreview(data, maxChars)};
    case RegistryValueType::Dword: {
      if (data.size() < 4) return {FormattedRegistryValue::Kind::Empty, {}};
      const uint32_t v = static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) | (static_cast<uint32_t>(data[2]) << 16) |
                         (static_cast<uint32_t>(data[3]) << 24);
      return {FormattedRegistryValue::Kind::Text, QString::asprintf("0x%08X (%u)", v, v)};
    }
    case RegistryValueType::DwordBigEndian: {
      if (data.size() < 4) return {FormattedRegistryValue::Kind::Empty, {}};
      const uint32_t v = (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) | (static_cast<uint32_t>(data[2]) << 8) |
                         static_cast<uint32_t>(data[3]);
      return {FormattedRegistryValue::Kind::Text, QString::asprintf("0x%08X (%u)", v, v)};
    }
    case RegistryValueType::Qword: {
      if (data.size() < 8) return {FormattedRegistryValue::Kind::Empty, {}};
      uint64_t v = 0;
      for (std::size_t i = 0; i < 8; ++i) v |= static_cast<uint64_t>(data[i]) << (i * 8);
      return {FormattedRegistryValue::Kind::Text,
              QString::asprintf("0x%016llX (%llu)", static_cast<unsigned long long>(v), static_cast<unsigned long long>(v))};
    }
    default: {
      constexpr std::size_t kMaxBytes = 64;
      const std::size_t shown = std::min(data.size(), kMaxBytes);
      QString hex;
      hex.reserve(static_cast<qsizetype>(shown * 3));
      for (std::size_t i = 0; i < shown; ++i) {
        if (i > 0) hex.append(' ');
        hex.append(QString::asprintf("%02X", data[i]));
      }
      if (data.size() > kMaxBytes) hex.append(QStringLiteral(" …"));
      return {FormattedRegistryValue::Kind::Text, hex};
    }
  }
}

}  // namespace uwf::app
