// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace uwf::windows::wmi {

class WmiValueConversionError final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class WmiValue {
 public:
  enum class Kind { None, Bool, Int, UInt, Double, String };

  WmiValue() = default;
  static WmiValue fromBool(bool v);
  static WmiValue fromInt(int64_t v);
  static WmiValue fromUInt(uint64_t v);
  static WmiValue fromDouble(double v);
  static WmiValue fromString(std::string v);

  [[nodiscard]] Kind kind() const { return static_cast<Kind>(m_data.index()); }
  [[nodiscard]] bool isValid() const { return !std::holds_alternative<std::monostate>(m_data); }

  // Conversions reject null, malformed or out-of-range values with
  // WmiValueConversionError rather than substituting defaults.
  [[nodiscard]] bool toBool() const;
  [[nodiscard]] int32_t toInt() const;
  [[nodiscard]] uint32_t toUInt() const;
  [[nodiscard]] int64_t toInt64() const;
  [[nodiscard]] uint64_t toUInt64() const;
  [[nodiscard]] double toDouble() const;
  [[nodiscard]] std::string toString() const;

 private:
  std::variant<std::monostate, bool, int64_t, uint64_t, double, std::string> m_data;
};

using WmiRow = std::map<std::string, WmiValue>;

struct WmiMethodOutput {
  WmiRow values;
  std::map<std::string, std::vector<WmiRow>> arrays;
};

enum class WmiClassStatus { Present, Missing };
enum class WmiPutMode { CreateOnly, UpdateOnly };

}  // namespace uwf::windows::wmi
