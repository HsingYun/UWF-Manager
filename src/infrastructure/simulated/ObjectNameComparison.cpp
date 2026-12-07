// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "foundation/text/ObjectNameComparison.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace uwf {
namespace {
struct UpperRange {
  std::uint16_t first;
  std::uint16_t last;
  std::uint8_t step;
  std::int32_t delta;
};

// Unicode BMP simple 1:1 uppercase mapping table (excluding legacy micro sign
// U+00B5 and long S U+017F, matching Windows ordinal case-insensitive semantics
// without Unicode case folding that would merge distinct objects such as ß/SS).
// Pure C++ keeps UwfFoundation/UwfDomain/UwfRequestPrecheck free of Qt on
// simulated platforms.
constexpr std::array<UpperRange, 186> kBmpSimpleUpper{{
    {0x0061u, 0x007Au, 1u, -32},    {0x00E0u, 0x00F6u, 1u, -32},    {0x00F8u, 0x00FEu, 1u, -32},   {0x00FFu, 0x00FFu, 1u, 121},
    {0x0101u, 0x012Fu, 2u, -1},     {0x0131u, 0x0131u, 1u, -232},   {0x0133u, 0x0137u, 2u, -1},    {0x013Au, 0x0148u, 2u, -1},
    {0x014Bu, 0x0177u, 2u, -1},     {0x017Au, 0x017Eu, 2u, -1},     {0x0180u, 0x0180u, 1u, 195},   {0x0183u, 0x0185u, 2u, -1},
    {0x0188u, 0x0188u, 1u, -1},     {0x018Cu, 0x018Cu, 1u, -1},     {0x0192u, 0x0192u, 1u, -1},    {0x0195u, 0x0195u, 1u, 97},
    {0x0199u, 0x0199u, 1u, -1},     {0x019Au, 0x019Au, 1u, 163},    {0x019Bu, 0x019Bu, 1u, 42561}, {0x019Eu, 0x019Eu, 1u, 130},
    {0x01A1u, 0x01A5u, 2u, -1},     {0x01A8u, 0x01A8u, 1u, -1},     {0x01ADu, 0x01ADu, 1u, -1},    {0x01B0u, 0x01B0u, 1u, -1},
    {0x01B4u, 0x01B6u, 2u, -1},     {0x01B9u, 0x01B9u, 1u, -1},     {0x01BDu, 0x01BDu, 1u, -1},    {0x01BFu, 0x01BFu, 1u, 56},
    {0x01C5u, 0x01C5u, 1u, -1},     {0x01C6u, 0x01C6u, 1u, -2},     {0x01C8u, 0x01C8u, 1u, -1},    {0x01C9u, 0x01C9u, 1u, -2},
    {0x01CBu, 0x01CBu, 1u, -1},     {0x01CCu, 0x01CCu, 1u, -2},     {0x01CEu, 0x01DCu, 2u, -1},    {0x01DDu, 0x01DDu, 1u, -79},
    {0x01DFu, 0x01EFu, 2u, -1},     {0x01F2u, 0x01F2u, 1u, -1},     {0x01F3u, 0x01F3u, 1u, -2},    {0x01F5u, 0x01F5u, 1u, -1},
    {0x01F9u, 0x021Fu, 2u, -1},     {0x0223u, 0x0233u, 2u, -1},     {0x023Cu, 0x023Cu, 1u, -1},    {0x023Fu, 0x0240u, 1u, 10815},
    {0x0242u, 0x0242u, 1u, -1},     {0x0247u, 0x024Fu, 2u, -1},     {0x0250u, 0x0250u, 1u, 10783}, {0x0251u, 0x0251u, 1u, 10780},
    {0x0252u, 0x0252u, 1u, 10782},  {0x0253u, 0x0253u, 1u, -210},   {0x0254u, 0x0254u, 1u, -206},  {0x0256u, 0x0257u, 1u, -205},
    {0x0259u, 0x0259u, 1u, -202},   {0x025Bu, 0x025Bu, 1u, -203},   {0x025Cu, 0x025Cu, 1u, 42319}, {0x0260u, 0x0260u, 1u, -205},
    {0x0261u, 0x0261u, 1u, 42315},  {0x0263u, 0x0263u, 1u, -207},   {0x0264u, 0x0264u, 1u, 42343}, {0x0265u, 0x0265u, 1u, 42280},
    {0x0266u, 0x0266u, 1u, 42308},  {0x0268u, 0x0268u, 1u, -209},   {0x0269u, 0x0269u, 1u, -211},  {0x026Au, 0x026Au, 1u, 42308},
    {0x026Bu, 0x026Bu, 1u, 10743},  {0x026Cu, 0x026Cu, 1u, 42305},  {0x026Fu, 0x026Fu, 1u, -211},  {0x0271u, 0x0271u, 1u, 10749},
    {0x0272u, 0x0272u, 1u, -213},   {0x0275u, 0x0275u, 1u, -214},   {0x027Du, 0x027Du, 1u, 10727}, {0x0280u, 0x0280u, 1u, -218},
    {0x0282u, 0x0282u, 1u, 42307},  {0x0283u, 0x0283u, 1u, -218},   {0x0287u, 0x0287u, 1u, 42282}, {0x0288u, 0x0288u, 1u, -218},
    {0x0289u, 0x0289u, 1u, -69},    {0x028Au, 0x028Bu, 1u, -217},   {0x028Cu, 0x028Cu, 1u, -71},   {0x0292u, 0x0292u, 1u, -219},
    {0x029Du, 0x029Du, 1u, 42261},  {0x029Eu, 0x029Eu, 1u, 42258},  {0x0345u, 0x0345u, 1u, 84},    {0x0371u, 0x0373u, 2u, -1},
    {0x0377u, 0x0377u, 1u, -1},     {0x037Bu, 0x037Du, 1u, 130},    {0x03ACu, 0x03ACu, 1u, -38},   {0x03ADu, 0x03AFu, 1u, -37},
    {0x03B1u, 0x03C1u, 1u, -32},    {0x03C2u, 0x03C2u, 1u, -31},    {0x03C3u, 0x03CBu, 1u, -32},   {0x03CCu, 0x03CCu, 1u, -64},
    {0x03CDu, 0x03CEu, 1u, -63},    {0x03D0u, 0x03D0u, 1u, -62},    {0x03D1u, 0x03D1u, 1u, -57},   {0x03D5u, 0x03D5u, 1u, -47},
    {0x03D6u, 0x03D6u, 1u, -54},    {0x03D7u, 0x03D7u, 1u, -8},     {0x03D9u, 0x03EFu, 2u, -1},    {0x03F0u, 0x03F0u, 1u, -86},
    {0x03F1u, 0x03F1u, 1u, -80},    {0x03F2u, 0x03F2u, 1u, 7},      {0x03F3u, 0x03F3u, 1u, -116},  {0x03F5u, 0x03F5u, 1u, -96},
    {0x03F8u, 0x03F8u, 1u, -1},     {0x03FBu, 0x03FBu, 1u, -1},     {0x0430u, 0x044Fu, 1u, -32},   {0x0450u, 0x045Fu, 1u, -80},
    {0x0461u, 0x0481u, 2u, -1},     {0x048Bu, 0x04BFu, 2u, -1},     {0x04C2u, 0x04CEu, 2u, -1},    {0x04CFu, 0x04CFu, 1u, -15},
    {0x04D1u, 0x052Fu, 2u, -1},     {0x0561u, 0x0586u, 1u, -48},    {0x10D0u, 0x10FAu, 1u, 3008},  {0x10FDu, 0x10FFu, 1u, 3008},
    {0x13F8u, 0x13FDu, 1u, -8},     {0x1C80u, 0x1C80u, 1u, -6254},  {0x1C81u, 0x1C81u, 1u, -6253}, {0x1C82u, 0x1C82u, 1u, -6244},
    {0x1C83u, 0x1C84u, 1u, -6242},  {0x1C85u, 0x1C85u, 1u, -6243},  {0x1C86u, 0x1C86u, 1u, -6236}, {0x1C87u, 0x1C87u, 1u, -6181},
    {0x1C88u, 0x1C88u, 1u, 35266},  {0x1C8Au, 0x1C8Au, 1u, -1},     {0x1D79u, 0x1D79u, 1u, 35332}, {0x1D7Du, 0x1D7Du, 1u, 3814},
    {0x1D8Eu, 0x1D8Eu, 1u, 35384},  {0x1E01u, 0x1E95u, 2u, -1},     {0x1E9Bu, 0x1E9Bu, 1u, -59},   {0x1EA1u, 0x1EFFu, 2u, -1},
    {0x1F00u, 0x1F07u, 1u, 8},      {0x1F10u, 0x1F15u, 1u, 8},      {0x1F20u, 0x1F27u, 1u, 8},     {0x1F30u, 0x1F37u, 1u, 8},
    {0x1F40u, 0x1F45u, 1u, 8},      {0x1F51u, 0x1F57u, 2u, 8},      {0x1F60u, 0x1F67u, 1u, 8},     {0x1F70u, 0x1F71u, 1u, 74},
    {0x1F72u, 0x1F75u, 1u, 86},     {0x1F76u, 0x1F77u, 1u, 100},    {0x1F78u, 0x1F79u, 1u, 128},   {0x1F7Au, 0x1F7Bu, 1u, 112},
    {0x1F7Cu, 0x1F7Du, 1u, 126},    {0x1FB0u, 0x1FB1u, 1u, 8},      {0x1FBEu, 0x1FBEu, 1u, -7205}, {0x1FD0u, 0x1FD1u, 1u, 8},
    {0x1FE0u, 0x1FE1u, 1u, 8},      {0x1FE5u, 0x1FE5u, 1u, 7},      {0x214Eu, 0x214Eu, 1u, -28},   {0x2170u, 0x217Fu, 1u, -16},
    {0x2184u, 0x2184u, 1u, -1},     {0x24D0u, 0x24E9u, 1u, -26},    {0x2C30u, 0x2C5Fu, 1u, -48},   {0x2C61u, 0x2C61u, 1u, -1},
    {0x2C65u, 0x2C65u, 1u, -10795}, {0x2C66u, 0x2C66u, 1u, -10792}, {0x2C68u, 0x2C6Cu, 2u, -1},    {0x2C73u, 0x2C73u, 1u, -1},
    {0x2C76u, 0x2C76u, 1u, -1},     {0x2C81u, 0x2CE3u, 2u, -1},     {0x2CECu, 0x2CEEu, 2u, -1},    {0x2CF3u, 0x2CF3u, 1u, -1},
    {0x2D00u, 0x2D25u, 1u, -7264},  {0x2D27u, 0x2D27u, 1u, -7264},  {0x2D2Du, 0x2D2Du, 1u, -7264}, {0xA641u, 0xA66Du, 2u, -1},
    {0xA681u, 0xA69Bu, 2u, -1},     {0xA723u, 0xA72Fu, 2u, -1},     {0xA733u, 0xA76Fu, 2u, -1},    {0xA77Au, 0xA77Cu, 2u, -1},
    {0xA77Fu, 0xA787u, 2u, -1},     {0xA78Cu, 0xA78Cu, 1u, -1},     {0xA791u, 0xA793u, 2u, -1},    {0xA794u, 0xA794u, 1u, 48},
    {0xA797u, 0xA7A9u, 2u, -1},     {0xA7B5u, 0xA7C3u, 2u, -1},     {0xA7C8u, 0xA7CAu, 2u, -1},    {0xA7CDu, 0xA7CDu, 1u, -1},
    {0xA7D1u, 0xA7D1u, 1u, -1},     {0xA7D7u, 0xA7DBu, 2u, -1},     {0xA7F6u, 0xA7F6u, 1u, -1},    {0xAB53u, 0xAB53u, 1u, -928},
    {0xAB70u, 0xABBFu, 1u, -38864}, {0xFF41u, 0xFF5Au, 1u, -32},
}};

consteval bool verifyTableSorted() {
  for (std::size_t index = 0; index < kBmpSimpleUpper.size(); ++index) {
    const auto& entry = kBmpSimpleUpper[index];
    if (entry.first > entry.last || (entry.step != 1u && entry.step != 2u)) return false;
    if (index > 0 && kBmpSimpleUpper[index - 1].last >= entry.first) return false;
  }
  return true;
}
static_assert(verifyTableSorted());

constexpr char16_t simpleUpperBmp(const char16_t unit) noexcept {
  const auto code = static_cast<std::uint16_t>(unit);
  if (code < 0x0080u) return (code >= 0x0061u && code <= 0x007Au) ? static_cast<char16_t>(code - 32u) : unit;
  const auto it = std::lower_bound(kBmpSimpleUpper.cbegin(), kBmpSimpleUpper.cend(), code,
                                   [](const UpperRange& range, const std::uint16_t value) { return range.last < value; });
  if (it != kBmpSimpleUpper.cend() && code >= it->first && ((code - it->first) % it->step) == 0u) {
    return static_cast<char16_t>(static_cast<std::int32_t>(code) + it->delta);
  }
  return unit;
}
}  // namespace

int compareObjectNames(const std::u16string_view left, const std::u16string_view right) {
  const std::size_t shared = std::min(left.size(), right.size());
  for (std::size_t index = 0; index < shared; ++index) {
    const auto first = simpleUpperBmp(left[index]);
    const auto second = simpleUpperBmp(right[index]);
    if (first != second) return first < second ? -1 : 1;
  }
  return left.size() == right.size() ? 0 : left.size() < right.size() ? -1 : 1;
}
}  // namespace uwf
