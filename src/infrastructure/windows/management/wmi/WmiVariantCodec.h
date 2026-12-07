// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

// clang-format off
#include <windows.h>
#include <oleauto.h>
#include <wbemidl.h>
// clang-format on

#include <new>
#include <string>
#include <utility>

#include "infrastructure/windows/management/wmi/WmiTypes.h"
#include "infrastructure/windows/resources/ComPtr.h"

namespace uwf::windows::wmi::detail {

class UniqueBstr final {
 public:
  UniqueBstr() = default;
  explicit UniqueBstr(const std::wstring& value) : m_value(SysAllocStringLen(value.data(), static_cast<UINT>(value.size()))) {
    if (!m_value) throw std::bad_alloc();
  }
  explicit UniqueBstr(const wchar_t* value) : m_value(SysAllocString(value)) {
    if (!m_value) throw std::bad_alloc();
  }
  ~UniqueBstr() { SysFreeString(m_value); }
  UniqueBstr(const UniqueBstr&) = delete;
  UniqueBstr& operator=(const UniqueBstr&) = delete;
  UniqueBstr(UniqueBstr&& other) noexcept : m_value(std::exchange(other.m_value, nullptr)) {}
  UniqueBstr& operator=(UniqueBstr&& other) noexcept {
    if (this != &other) {
      SysFreeString(m_value);
      m_value = std::exchange(other.m_value, nullptr);
    }
    return *this;
  }
  [[nodiscard]] static UniqueBstr adopt(BSTR value) noexcept { return UniqueBstr(value, AdoptTag{}); }
  [[nodiscard]] BSTR get() const noexcept { return m_value; }
  [[nodiscard]] BSTR release() noexcept { return std::exchange(m_value, nullptr); }
  [[nodiscard]] operator BSTR() const noexcept { return m_value; }

 private:
  struct AdoptTag {};
  UniqueBstr(BSTR value, AdoptTag) noexcept : m_value(value) {}
  BSTR m_value = nullptr;
};

class UniqueVariant final {
 public:
  UniqueVariant() { VariantInit(&m_value); }
  ~UniqueVariant() { VariantClear(&m_value); }
  UniqueVariant(const UniqueVariant&) = delete;
  UniqueVariant& operator=(const UniqueVariant&) = delete;
  [[nodiscard]] VARIANT* put() noexcept { return &m_value; }
  [[nodiscard]] VARIANT& get() noexcept { return m_value; }
  [[nodiscard]] const VARIANT& get() const noexcept { return m_value; }

 private:
  VARIANT m_value;
};

class ScopedComErrorInfo final {
 public:
  ScopedComErrorInfo() noexcept { SetErrorInfo(0, nullptr); }
  ~ScopedComErrorInfo() noexcept { SetErrorInfo(0, nullptr); }
  ScopedComErrorInfo(const ScopedComErrorInfo&) = delete;
  ScopedComErrorInfo& operator=(const ScopedComErrorInfo&) = delete;
};

enum class PathRequirement { Optional, Required };

struct PreparedMethodCall {
  UniqueBstr objectPath;
  UniqueBstr methodName;
  ComPtr<IWbemClassObject> inputs;
  std::string className;
};

[[nodiscard]] std::string hrText(HRESULT hr);
[[nodiscard]] std::string appendExtendedErrorDetail(std::string detail) noexcept;
[[noreturn]] void throwComFailure(HRESULT hr, std::string operation, std::string detail);
[[noreturn]] void throwWriteInvocationFailure(HRESULT hr, std::string operation, std::string detail);
void valueToVariant(const WmiValue& src, VARIANT& v, const std::string& operation, const std::string& subject);
[[nodiscard]] WmiRow readObjectProps(IWbemClassObject& object, PathRequirement pathRequirement, const std::string& operation);
[[nodiscard]] std::string classNameFromObjectPath(const std::string& objectPath);
[[nodiscard]] PreparedMethodCall prepareMethodCall(IWbemClassObject& classObject, std::string className, const std::string& objectPath,
                                                   const std::string& methodName, const WmiRow& inputs);
[[nodiscard]] WmiMethodOutput decodeMethodOutput(IWbemClassObject& output, const std::string& className, const std::string& methodName);
[[nodiscard]] WmiMethodOutput decodeWriteMethodOutput(IWbemClassObject* output, const std::string& className, const std::string& methodName,
                                                      const std::string& operation);

}  // namespace uwf::windows::wmi::detail
