// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/management/wmi/WmiVariantCodec.h"

#include <bit>
#include <exception>
#include <format>
#include <limits>
#include <vector>

#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/management/wmi/WmiException.h"
#include "infrastructure/windows/management/wmi/WmiMethodCompletion.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows::wmi::detail {
namespace {

std::string bstrToUtf8(const BSTR value, const std::string& operation) {
  if (!value) return {};
  try {
    return wideToUtf8(std::wstring_view(value, SysStringLen(value)));
  } catch (const WindowsSystemError& error) {
    if (error.code().value() != ERROR_NO_UNICODE_TRANSLATION) throw;
    std::throw_with_nested(WmiDecodeError(operation, error.what()));
  }
}

class WbemEnumeration final {
 public:
  WbemEnumeration(IWbemClassObject& object, const std::string& operation) : m_object(object) {
    const HRESULT hr = m_object.BeginEnumeration(WBEM_FLAG_NONSYSTEM_ONLY);
    if (isWmiConnectionFailure(static_cast<int32_t>(hr))) {
      throw WmiTransportError(static_cast<int32_t>(hr), operation, std::format("BeginEnumeration failed: {}", hrText(hr)));
    }
    if (FAILED(hr)) throw WmiDecodeError(operation, std::format("BeginEnumeration failed: {}", hrText(hr)));
  }
  ~WbemEnumeration() {
    if (!m_finished) m_object.EndEnumeration();
  }
  WbemEnumeration(const WbemEnumeration&) = delete;
  WbemEnumeration& operator=(const WbemEnumeration&) = delete;

  void finish(const std::string& operation) {
    if (m_finished) return;
    const HRESULT hr = m_object.EndEnumeration();
    m_finished = true;
    if (isWmiConnectionFailure(static_cast<int32_t>(hr))) {
      throw WmiTransportError(static_cast<int32_t>(hr), operation, std::format("EndEnumeration failed: {}", hrText(hr)));
    }
    if (FAILED(hr)) throw WmiDecodeError(operation, std::format("EndEnumeration failed: {}", hrText(hr)));
  }

 private:
  IWbemClassObject& m_object;
  bool m_finished = false;
};

std::string extendedErrorDetail() noexcept {
  try {
    ComPtr<IErrorInfo> errorInfo;
    if (GetErrorInfo(0, errorInfo.put()) != S_OK || !errorInfo) return {};
    BSTR rawDescription = nullptr;
    if (errorInfo->GetDescription(&rawDescription) != S_OK || !rawDescription) return {};
    const UniqueBstr description = UniqueBstr::adopt(rawDescription);
    return bstrToUtf8(description.get(), "read WMI error description");
  } catch (...) {
    return {};
  }
}

WmiValue variantToValue(const VARIANT& v, const CIMTYPE cimType, const std::string& operation) {
  switch (v.vt) {
    case VT_NULL:
    case VT_EMPTY:
      return {};
    case VT_BOOL:
      return WmiValue::fromBool(v.boolVal != VARIANT_FALSE);
    case VT_I1:
      if (cimType == CIM_UINT8) return WmiValue::fromUInt(static_cast<std::uint8_t>(v.cVal));
      return WmiValue::fromInt(static_cast<std::int8_t>(v.cVal));
    case VT_UI1:
      return WmiValue::fromUInt(v.bVal);
    case VT_I2:
      if (cimType == CIM_UINT16) return WmiValue::fromUInt(static_cast<uint16_t>(v.iVal));
      return WmiValue::fromInt(v.iVal);
    case VT_I4:
      // WMI boxes CIM_UINT32 as VT_I4; CIMTYPE preserves unsigned HRESULT bits.
      if (cimType == CIM_UINT32) return WmiValue::fromUInt(static_cast<uint32_t>(v.lVal));
      return WmiValue::fromInt(v.lVal);
    case VT_UI2:
      return WmiValue::fromUInt(v.uiVal);
    case VT_UI4:
      return WmiValue::fromUInt(v.ulVal);
    case VT_INT:
      if (cimType == CIM_UINT32) return WmiValue::fromUInt(static_cast<std::uint32_t>(v.intVal));
      return WmiValue::fromInt(v.intVal);
    case VT_UINT:
      return WmiValue::fromUInt(v.uintVal);
    case VT_I8:
      if (cimType == CIM_UINT64) return WmiValue::fromUInt(static_cast<uint64_t>(v.llVal));
      return WmiValue::fromInt(v.llVal);
    case VT_UI8:
      return WmiValue::fromUInt(v.ullVal);
    case VT_R4:
      return WmiValue::fromDouble(v.fltVal);
    case VT_R8:
      return WmiValue::fromDouble(v.dblVal);
    case VT_BSTR:
      return WmiValue::fromString(bstrToUtf8(v.bstrVal, operation));
    case VT_DATE:
      return WmiValue::fromDouble(v.date);
    default:
      throw WmiDecodeError(operation, std::format("unsupported VARIANT type {}", static_cast<unsigned>(v.vt)));
  }
}

// Embedded output arrays contain IWbemClassObject references or BSTR MOF text.
std::vector<WmiRow> expandArrayVariant(const VARIANT& v, const std::string& operation) {
  if (!(v.vt & VT_ARRAY) || !v.parray) {
    throw WmiDecodeError(operation, "output value is not an array");
  }

  SAFEARRAY* sa = v.parray;
  if (SafeArrayGetDim(sa) != 1) {
    throw WmiDecodeError(operation, "only one-dimensional WMI output arrays are supported");
  }
  VARTYPE vt = VT_EMPTY;
  HRESULT hr = SafeArrayGetVartype(sa, &vt);
  if (FAILED(hr)) throw WmiDecodeError(operation, std::format("SafeArrayGetVartype failed: {}", hrText(hr)));
  LONG lb = 0, ub = 0;
  hr = SafeArrayGetLBound(sa, 1, &lb);
  if (FAILED(hr)) throw WmiDecodeError(operation, std::format("SafeArrayGetLBound failed: {}", hrText(hr)));
  hr = SafeArrayGetUBound(sa, 1, &ub);
  if (FAILED(hr)) throw WmiDecodeError(operation, std::format("SafeArrayGetUBound failed: {}", hrText(hr)));

  std::vector<WmiRow> rows;
  if (ub < lb) return rows;
  for (LONG i = lb;; ++i) {
    if (vt == VT_UNKNOWN) {
      ComPtr<IUnknown> unknown;
      hr = SafeArrayGetElement(sa, &i, unknown.put());
      if (FAILED(hr)) throw WmiDecodeError(operation, std::format("SafeArrayGetElement({}) failed: {}", i, hrText(hr)));
      if (!unknown) throw WmiDecodeError(operation, std::format("SafeArrayGetElement({}) returned a null IUnknown", i));
      ComPtr<IWbemClassObject> item;
      hr = unknown->QueryInterface(IID_IWbemClassObject, item.putVoid());
      if (FAILED(hr) || !item) throw WmiDecodeError(operation, std::format("array element is not an IWbemClassObject: {}", hrText(hr)));
      rows.push_back(readObjectProps(*item, PathRequirement::Optional, operation));
    } else if (vt == VT_BSTR) {
      BSTR raw = nullptr;
      hr = SafeArrayGetElement(sa, &i, &raw);
      if (FAILED(hr)) throw WmiDecodeError(operation, std::format("SafeArrayGetElement({}) failed: {}", i, hrText(hr)));
      if (!raw) throw WmiDecodeError(operation, std::format("SafeArrayGetElement({}) returned a null BSTR", i));
      const UniqueBstr string = UniqueBstr::adopt(raw);
      WmiRow row;
      row.emplace("__MOF", WmiValue::fromString(bstrToUtf8(string.get(), operation)));
      rows.push_back(std::move(row));
    } else {
      throw WmiDecodeError(operation, std::format("unsupported WMI output array element type {}", static_cast<unsigned>(vt)));
    }
    if (i == ub) break;
  }
  return rows;
}

bool isGuaranteedPreExecutionWmiError(const HRESULT hr) noexcept {
  // These COM/WMI failures occur during RPC dispatch, class/method lookup, or
  // provider activation before any provider mutation executes.
  // WBEM_E_NOT_SUPPORTED and WBEM_E_ACCESS_DENIED are intentionally excluded:
  // the UWF WMI provider can return those statuses after partial mutations
  // (such as binding changes, volume creation, or threshold updates).
  return hr == RPC_E_SERVER_DIED_DNE || hr == HRESULT_FROM_WIN32(RPC_S_CALL_FAILED_DNE) || hr == static_cast<HRESULT>(WBEM_E_PROVIDER_NOT_FOUND) ||
         hr == static_cast<HRESULT>(WBEM_E_PROVIDER_LOAD_FAILURE) || hr == static_cast<HRESULT>(WBEM_E_INVALID_CLASS) ||
         hr == static_cast<HRESULT>(WBEM_E_INVALID_METHOD);
}

}  // namespace

std::string hrText(const HRESULT hr) {
  std::string description;
  try {
    description = windowsErrorMessage(static_cast<std::uint32_t>(hr));
  } catch (...) {
    // Message conversion must not obscure the original HRESULT.
  }
  if (description.empty()) return std::format("HRESULT 0x{:08x}", static_cast<uint32_t>(hr));
  return std::format("{} (0x{:08x})", description, static_cast<uint32_t>(hr));
}

std::string appendExtendedErrorDetail(std::string detail) noexcept {
  if (const std::string extended = extendedErrorDetail(); !extended.empty()) {
    try {
      detail += std::format("; provider detail: {}", extended);
    } catch (...) {
    }
  }
  return detail;
}

void throwComFailure(const HRESULT hr, std::string operation, std::string detail) {
  if (isWmiConnectionFailure(static_cast<int32_t>(hr))) {
    throw WmiTransportError(static_cast<int32_t>(hr), std::move(operation), std::move(detail));
  }
  throw WmiInfrastructureError(static_cast<int32_t>(hr), std::move(operation), std::move(detail));
}

// A dispatched write's HRESULT cannot rule out partial provider effects unless
// COM/WMI proves the failure occurred strictly before provider execution.
void throwWriteInvocationFailure(const HRESULT hr, std::string operation, std::string detail) {
  if (isGuaranteedPreExecutionWmiError(hr)) throwComFailure(hr, std::move(operation), std::move(detail));
  throw WmiInvocationUncertain(static_cast<int32_t>(hr), std::move(operation), std::move(detail));
}

// Encodes supported scalars; the caller owns VariantClear.
void valueToVariant(const WmiValue& src, VARIANT& v, const std::string& operation, const std::string& subject) {
  VariantInit(&v);
  switch (src.kind()) {
    case WmiValue::Kind::Bool:
      v.vt = VT_BOOL;
      v.boolVal = src.toBool() ? VARIANT_TRUE : VARIANT_FALSE;
      return;
    case WmiValue::Kind::Int: {
      const int64_t value = src.toInt64();
      if (value < std::numeric_limits<LONG>::min() || value > std::numeric_limits<LONG>::max()) {
        throw WmiProtocolError(operation, subject + " is outside the supported Int32 range");
      }
      v.vt = VT_I4;
      v.lVal = static_cast<LONG>(value);
      return;
    }
    case WmiValue::Kind::UInt: {
      // CIM_UINT32 inputs require VT_I4, not VT_UI4; see SDK "Numbers (WMI)":
      // learn.microsoft.com/windows/win32/wmisdk/numbers.
      const uint64_t value = src.toUInt64();
      if (value > std::numeric_limits<uint32_t>::max()) {
        throw WmiProtocolError(operation, subject + " is outside the supported UInt32 input range");
      }
      v.vt = VT_I4;
      static_assert(sizeof(LONG) == sizeof(uint32_t));
      v.lVal = std::bit_cast<LONG>(static_cast<uint32_t>(value));
      return;
    }
    case WmiValue::Kind::Double:
      v.vt = VT_R8;
      v.dblVal = src.toDouble();
      return;
    case WmiValue::Kind::String: {
      const auto w = utf8ToWide(src.toString());
      UniqueBstr encoded(w);
      v.vt = VT_BSTR;
      v.bstrVal = encoded.release();
      return;
    }
    default:
      throw WmiProtocolError(operation, subject + " is null or has an unsupported type");
  }
}

WmiRow readObjectProps(IWbemClassObject& object, const PathRequirement pathRequirement, const std::string& operation) {
  WmiRow row;
  WbemEnumeration enumeration(object, operation);
  while (true) {
    BSTR rawName = nullptr;
    UniqueVariant value;
    CIMTYPE type = 0;
    const HRESULT hr = object.Next(0, &rawName, value.put(), &type, nullptr);
    UniqueBstr name = UniqueBstr::adopt(rawName);
    if (hr == WBEM_S_NO_MORE_DATA) break;
    if (hr != WBEM_S_NO_ERROR) {
      if (isWmiConnectionFailure(static_cast<int32_t>(hr))) {
        throw WmiTransportError(static_cast<int32_t>(hr), operation, std::format("property enumeration failed: {}", hrText(hr)));
      }
      throw WmiDecodeError(operation, std::format("property enumeration failed: {}", hrText(hr)));
    }
    if (!rawName) throw WmiDecodeError(operation, "property enumeration returned a value without a name");
    const std::string key = bstrToUtf8(name.get(), operation);
    if (!row.emplace(key, variantToValue(value.get(), type, operation)).second) {
      throw WmiDecodeError(operation, "property enumeration returned duplicate field '" + key + "'");
    }
  }
  enumeration.finish(operation);

  UniqueVariant path;
  const UniqueBstr pathName(L"__PATH");
  const HRESULT pathHr = object.Get(pathName, 0, path.put(), nullptr, nullptr);
  if (isWmiConnectionFailure(static_cast<int32_t>(pathHr))) {
    throw WmiTransportError(static_cast<int32_t>(pathHr), operation, std::format("Get(__PATH) failed: {}", hrText(pathHr)));
  }
  if (pathHr == static_cast<HRESULT>(WBEM_E_NOT_FOUND) && pathRequirement == PathRequirement::Optional) return row;
  if (FAILED(pathHr)) {
    throw WmiDecodeError(operation, std::format("Get(__PATH) failed: {}", hrText(pathHr)));
  }
  if (path.get().vt == VT_BSTR && path.get().bstrVal && SysStringLen(path.get().bstrVal) != 0) {
    if (!row.emplace("__PATH", WmiValue::fromString(bstrToUtf8(path.get().bstrVal, operation))).second) {
      throw WmiDecodeError(operation, "property enumeration returned duplicate field '__PATH'");
    }
  } else if (pathRequirement == PathRequirement::Required) {
    throw WmiDecodeError(operation, std::format("locatable object has no string __PATH (VARIANT type {})", static_cast<unsigned>(path.get().vt)));
  }
  return row;
}

std::string classNameFromObjectPath(const std::string& objectPath) {
  std::string className = objectPath;
  const auto keyStart = className.find_first_of(".=\"");
  if (const auto colon = className.find(':'); colon != std::string::npos && (keyStart == std::string::npos || colon < keyStart)) {
    className = className.substr(colon + 1);
  }
  if (const auto delimiter = className.find_first_of(".="); delimiter != std::string::npos) className.resize(delimiter);
  return className;
}

PreparedMethodCall prepareMethodCall(IWbemClassObject& classObject, std::string className, const std::string& objectPath, const std::string& methodName,
                                     const WmiRow& inputs) {
  const std::string operation = std::format("prepare WMI method {} on {}", methodName, objectPath);
  PreparedMethodCall prepared;
  prepared.className = std::move(className);
  prepared.methodName = UniqueBstr(utf8ToWide(methodName));
  ComPtr<IWbemClassObject> signature;
  HRESULT hr = classObject.GetMethod(prepared.methodName, 0, signature.put(), nullptr);
  if (FAILED(hr)) throwComFailure(hr, operation, std::format("GetMethod({}::{}) failed: {}", prepared.className, methodName, hrText(hr)));

  if (signature) {
    hr = signature->SpawnInstance(0, prepared.inputs.put());
    if (FAILED(hr)) throwComFailure(hr, operation, std::format("SpawnInstance({}::{}) failed: {}", prepared.className, methodName, hrText(hr)));
  }
  if (!inputs.empty() && !prepared.inputs) throw WmiProtocolError(operation, std::format("{}::{} has no input signature", prepared.className, methodName));
  for (const auto& [name, value] : inputs) {
    UniqueVariant variant;
    valueToVariant(value, variant.get(), operation, "input parameter " + name);
    const UniqueBstr parameterName(utf8ToWide(name));
    const HRESULT putHr = prepared.inputs->Put(parameterName, 0, &variant.get(), 0);
    if (FAILED(putHr)) throwComFailure(putHr, operation, std::format("inParams->Put({}) failed: {}", name, hrText(putHr)));
  }

  prepared.objectPath = UniqueBstr(utf8ToWide(objectPath));
  return prepared;
}

WmiMethodOutput decodeMethodOutput(IWbemClassObject& output, const std::string& className, const std::string& methodName) {
  const std::string operation = std::format("invoke WMI method {}::{}", className, methodName);

  // Decode ReturnValue first to preserve failures even if other outputs are
  // malformed. A failed mutating method may retain earlier system effects.
  UniqueVariant returnValueVariant;
  CIMTYPE returnValueType = 0;
  const UniqueBstr returnValueName(L"ReturnValue");
  const HRESULT returnValueHr = output.Get(returnValueName, 0, returnValueVariant.put(), &returnValueType, nullptr);
  if (isWmiConnectionFailure(static_cast<int32_t>(returnValueHr))) {
    throw WmiTransportError(static_cast<int32_t>(returnValueHr), operation, std::format("reading ReturnValue failed: {}", hrText(returnValueHr)));
  }
  if (FAILED(returnValueHr)) {
    throw WmiDecodeError(operation, std::format("reading ReturnValue failed: {}", hrText(returnValueHr)));
  }
  const auto& status = returnValueVariant.get();
  if (returnValueType != CIM_UINT32 || (status.vt != VT_I4 && status.vt != VT_UI4)) {
    throw WmiProtocolError(operation, std::format("expected a uint32 ReturnValue, received CIM type {} and VARIANT type {}", returnValueType, status.vt));
  }
  const auto providerReturnValue = status.vt == VT_UI4 ? static_cast<uint32_t>(status.ulVal) : std::bit_cast<uint32_t>(status.lVal);
  if (providerReturnValue != 0) throw WmiProviderError(providerReturnValue, operation);

  WmiMethodOutput decoded;
  WbemEnumeration enumeration(output, operation);
  while (true) {
    BSTR rawName = nullptr;
    UniqueVariant value;
    CIMTYPE type = 0;
    const HRESULT nextHr = output.Next(0, &rawName, value.put(), &type, nullptr);
    const UniqueBstr name = UniqueBstr::adopt(rawName);
    if (nextHr == WBEM_S_NO_MORE_DATA) break;
    if (nextHr != WBEM_S_NO_ERROR) {
      if (isWmiConnectionFailure(static_cast<int32_t>(nextHr)))
        throw WmiTransportError(static_cast<int32_t>(nextHr), operation, std::format("output enumeration failed: {}", hrText(nextHr)));
      throw WmiDecodeError(operation, std::format("output enumeration failed: {}", hrText(nextHr)));
    }
    if (!rawName) throw WmiDecodeError(operation, "output enumeration returned a value without a name");

    const std::string key = bstrToUtf8(name.get(), operation);
    if (value.get().vt & VT_ARRAY) {
      if (decoded.values.contains(key) || !decoded.arrays.emplace(key, expandArrayVariant(value.get(), operation)).second) {
        throw WmiDecodeError(operation, "response returned duplicate output '" + key + "'");
      }
    } else {
      if (decoded.arrays.contains(key) || !decoded.values.emplace(key, variantToValue(value.get(), type, operation)).second) {
        throw WmiDecodeError(operation, "response returned duplicate output '" + key + "'");
      }
    }
  }
  enumeration.finish(operation);

  return decoded;
}

WmiMethodOutput decodeWriteMethodOutput(IWbemClassObject* output, const std::string& className, const std::string& methodName, const std::string& operation) {
  try {
    if (!output) throw WmiProtocolError(operation, "provider returned no output parameters");
    return decodeMethodOutput(*output, className, methodName);
  } catch (WmiException& error) {
    error.markWriteUncertain();
    throw;
  } catch (const std::exception& error) {
    std::throw_with_nested(WmiInvocationUncertain(operation, "provider outcome could not be decoded: " + std::string(error.what())));
  } catch (...) {
    throw WmiInvocationUncertain(operation, "provider outcome could not be decoded because of a non-standard exception");
  }
}

}  // namespace uwf::windows::wmi::detail
