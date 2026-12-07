// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

namespace uwf::core {

struct ObservedUnknown {
  constexpr bool operator==(const ObservedUnknown&) const = default;
};
struct ObservedUnsupported {
  constexpr bool operator==(const ObservedUnsupported&) const = default;
};

// Mutually exclusive observation sum type:
// - FailureT = void: {Unknown, T, Unsupported}
// - FailureT != void: {Unknown, T, Unsupported, FailureT}
// Named factories only; implicit value, bool, and optional conversions are forbidden.
template <class T, class FailureT = void>
class Observed {
  using Storage = std::conditional_t<std::is_void_v<FailureT>, std::variant<ObservedUnknown, T, ObservedUnsupported>,
                                     std::variant<ObservedUnknown, T, ObservedUnsupported, FailureT>>;
  using FailureParam = std::conditional_t<std::is_void_v<FailureT>, ObservedUnsupported, FailureT>;

 public:
  constexpr Observed() = default;

  [[nodiscard]] static constexpr Observed unknown() noexcept { return {}; }
  [[nodiscard]] static constexpr Observed observed(T value) { return Observed{std::in_place_type<T>, std::move(value)}; }
  [[nodiscard]] static constexpr Observed unsupported() noexcept { return Observed{std::in_place_type<ObservedUnsupported>}; }
  [[nodiscard]] static constexpr Observed failed(FailureParam failure)
    requires(!std::is_void_v<FailureT>)
  {
    return Observed{std::in_place_type<FailureT>, std::move(failure)};
  }

  [[nodiscard]] constexpr bool isUnknown() const noexcept { return std::holds_alternative<ObservedUnknown>(m_storage); }
  [[nodiscard]] constexpr bool hasValue() const noexcept { return std::holds_alternative<T>(m_storage); }
  [[nodiscard]] constexpr bool isUnsupported() const noexcept { return std::holds_alternative<ObservedUnsupported>(m_storage); }
  [[nodiscard]] constexpr bool isFailed() const noexcept
    requires(!std::is_void_v<FailureT>)
  {
    return std::holds_alternative<FailureT>(m_storage);
  }

  [[nodiscard]] constexpr const T* valuePtr() const noexcept { return std::get_if<T>(&m_storage); }
  [[nodiscard]] constexpr T* valuePtr() noexcept { return std::get_if<T>(&m_storage); }
  [[nodiscard]] constexpr std::optional<T> observedValue() const {
    if (const auto* value = valuePtr()) return *value;
    return std::nullopt;
  }
  [[nodiscard]] constexpr const FailureParam* failure() const noexcept
    requires(!std::is_void_v<FailureT>)
  {
    return std::get_if<FailureT>(&m_storage);
  }

  constexpr void set(T value) { m_storage.template emplace<T>(std::move(value)); }
  constexpr void reset() noexcept { m_storage.template emplace<ObservedUnknown>(); }

  [[nodiscard]] constexpr bool operator==(const Observed&) const = default;

 private:
  template <class Alternative, class... Args>
  constexpr explicit Observed(std::in_place_type_t<Alternative> tag, Args&&... args) : m_storage(tag, std::forward<Args>(args)...) {}

  Storage m_storage{ObservedUnknown{}};
};

}  // namespace uwf::core
