// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/management/wmi/WmiTypes.h"

#include <bit>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

#include "foundation/text/StringUtil.h"

namespace uwf::windows::wmi {

namespace {
bool isExactlyRepresentableAsDouble(const uint64_t magnitude) noexcept {
  if (magnitude == 0) return true;
  constexpr int kDoubleSignificandBits = std::numeric_limits<double>::digits;
  const int significantBits = std::numeric_limits<uint64_t>::digits - std::countl_zero(magnitude);
  if (significantBits <= kDoubleSignificandBits) return true;
  const int discardedBits = significantBits - kDoubleSignificandBits;
  const uint64_t discardedMask = (uint64_t{1} << discardedBits) - 1;
  return (magnitude & discardedMask) == 0;
}

uint64_t magnitudeOf(const int64_t value) noexcept { return value < 0 ? static_cast<uint64_t>(-(value + 1)) + 1 : static_cast<uint64_t>(value); }

}  // namespace

WmiValue WmiValue::fromBool(bool v) {
  WmiValue x;
  x.m_data.emplace<bool>(v);
  return x;
}
WmiValue WmiValue::fromInt(int64_t v) {
  WmiValue x;
  x.m_data.emplace<int64_t>(v);
  return x;
}
WmiValue WmiValue::fromUInt(uint64_t v) {
  WmiValue x;
  x.m_data.emplace<uint64_t>(v);
  return x;
}
WmiValue WmiValue::fromDouble(double v) {
  WmiValue x;
  x.m_data.emplace<double>(v);
  return x;
}
WmiValue WmiValue::fromString(std::string v) {
  WmiValue x;
  x.m_data.emplace<std::string>(std::move(v));
  return x;
}

bool WmiValue::toBool() const {
  switch (kind()) {
    case Kind::Bool:
      return std::get<bool>(m_data);
    case Kind::Int:
      return std::get<int64_t>(m_data) != 0;
    case Kind::UInt:
      return std::get<uint64_t>(m_data) != 0;
    case Kind::Double: {
      const double value = std::get<double>(m_data);
      if (!std::isfinite(value)) throw WmiValueConversionError("non-finite Double is not a boolean");
      return value != 0.0;
    }
    case Kind::String: {
      const auto& text = std::get<std::string>(m_data);
      const std::string folded = toLowerAscii(text);
      if (folded == "true" || folded == "1") return true;
      if (folded == "false" || folded == "0") return false;
      throw WmiValueConversionError(std::format("'{}' is not a boolean", text));
    }
    default:
      throw WmiValueConversionError("null WMI value is not a boolean");
  }
}

int32_t WmiValue::toInt() const {
  const int64_t v = toInt64();
  if (v < INT32_MIN || v > INT32_MAX) throw WmiValueConversionError(std::format("{} is outside the Int32 range", v));
  return static_cast<int32_t>(v);
}

uint32_t WmiValue::toUInt() const {
  const uint64_t v = toUInt64();
  if (v > UINT32_MAX) throw WmiValueConversionError(std::format("{} is outside the UInt32 range", v));
  return static_cast<uint32_t>(v);
}

int64_t WmiValue::toInt64() const {
  switch (kind()) {
    case Kind::Bool:
      return std::get<bool>(m_data) ? 1 : 0;
    case Kind::Int:
      return std::get<int64_t>(m_data);
    case Kind::UInt: {
      const uint64_t value = std::get<uint64_t>(m_data);
      if (value > static_cast<uint64_t>(INT64_MAX)) throw WmiValueConversionError(std::format("{} is outside the Int64 range", value));
      return static_cast<int64_t>(value);
    }
    case Kind::Double: {
      const double value = std::get<double>(m_data);
      if (!std::isfinite(value) || std::trunc(value) != value || value < static_cast<double>(INT64_MIN) || value >= -static_cast<double>(INT64_MIN)) {
        throw WmiValueConversionError(std::format("{} is not an exact Int64", value));
      }
      return static_cast<int64_t>(value);
    }
    case Kind::String: {
      const auto& text = std::get<std::string>(m_data);
      int64_t value = 0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, 10);
      if (error != std::errc{} || end != text.data() + text.size()) {
        throw WmiValueConversionError(std::format("'{}' is not an Int64", text));
      }
      return value;
    }
    default:
      throw WmiValueConversionError("null WMI value is not an Int64");
  }
}

uint64_t WmiValue::toUInt64() const {
  switch (kind()) {
    case Kind::Bool:
      return std::get<bool>(m_data) ? 1u : 0u;
    case Kind::Int: {
      const int64_t value = std::get<int64_t>(m_data);
      if (value < 0) throw WmiValueConversionError(std::format("{} is outside the UInt64 range", value));
      return static_cast<uint64_t>(value);
    }
    case Kind::UInt:
      return std::get<uint64_t>(m_data);
    case Kind::Double: {
      const double value = std::get<double>(m_data);
      if (!std::isfinite(value) || std::trunc(value) != value || value < 0 || value >= -static_cast<double>(INT64_MIN) * 2.0) {
        throw WmiValueConversionError(std::format("{} is not an exact UInt64", value));
      }
      return static_cast<uint64_t>(value);
    }
    case Kind::String: {
      const auto& text = std::get<std::string>(m_data);
      uint64_t value = 0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, 10);
      if (error != std::errc{} || end != text.data() + text.size()) {
        throw WmiValueConversionError(std::format("'{}' is not a UInt64", text));
      }
      return value;
    }
    default:
      throw WmiValueConversionError("null WMI value is not a UInt64");
  }
}

double WmiValue::toDouble() const {
  switch (kind()) {
    case Kind::Bool:
      return std::get<bool>(m_data) ? 1.0 : 0.0;
    case Kind::Int: {
      const int64_t value = std::get<int64_t>(m_data);
      if (!isExactlyRepresentableAsDouble(magnitudeOf(value))) {
        throw WmiValueConversionError(std::format("{} cannot be represented exactly as a Double", value));
      }
      return static_cast<double>(value);
    }
    case Kind::UInt: {
      const uint64_t value = std::get<uint64_t>(m_data);
      if (!isExactlyRepresentableAsDouble(value)) {
        throw WmiValueConversionError(std::format("{} cannot be represented exactly as a Double", value));
      }
      return static_cast<double>(value);
    }
    case Kind::Double: {
      const double value = std::get<double>(m_data);
      if (!std::isfinite(value)) throw WmiValueConversionError("non-finite WMI value is not a Double");
      return value;
    }
    case Kind::String: {
      const auto& text = std::get<std::string>(m_data);
      double value = 0.0;
      const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, std::chars_format::general);
      if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) {
        throw WmiValueConversionError(std::format("'{}' is not a Double", text));
      }
      return value;
    }
    default:
      throw WmiValueConversionError("null WMI value is not a Double");
  }
}

std::string WmiValue::toString() const {
  switch (kind()) {
    case Kind::Bool:
      return std::get<bool>(m_data) ? "true" : "false";
    case Kind::Int:
      return std::format("{}", std::get<int64_t>(m_data));
    case Kind::UInt:
      return std::format("{}", std::get<uint64_t>(m_data));
    case Kind::Double: {
      const double value = std::get<double>(m_data);
      if (!std::isfinite(value)) throw WmiValueConversionError("non-finite WMI value is not a String");
      return std::format("{}", value);
    }
    case Kind::String:
      return std::get<std::string>(m_data);
    default:
      throw WmiValueConversionError("null WMI value is not a String");
  }
}

}  // namespace uwf::windows::wmi
