// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

// COM API declarations require Win32 base types first.
// clang-format off
#include <windows.h>
#include <combaseapi.h>
// clang-format on

namespace uwf::windows {

enum class ComApartmentMode : DWORD {
  Multithreaded = COINIT_MULTITHREADED,
  SingleThreaded = COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE,
};

// Acquires a COM apartment lease on the current thread and pairs every
// succeeded CoInitializeEx call with CoUninitialize on destruction.
class ScopedComApartment final {
 public:
  explicit ScopedComApartment(const ComApartmentMode mode) noexcept : m_status(CoInitializeEx(nullptr, static_cast<DWORD>(mode))) {}

  // Acquires an MTA lease, or a matching STA lease when the calling thread
  // already belongs to an STA, so COM proxies outlive the caller's scope.
  [[nodiscard]] static ScopedComApartment acquireMtaOrMatchingSta() noexcept {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (hr == RPC_E_CHANGED_MODE) hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    return ScopedComApartment(hr, RawStatusTag{});
  }

  ~ScopedComApartment() noexcept {
    if (SUCCEEDED(m_status)) CoUninitialize();
  }

  ScopedComApartment(const ScopedComApartment&) = delete;
  ScopedComApartment& operator=(const ScopedComApartment&) = delete;

  [[nodiscard]] HRESULT status() const noexcept { return m_status; }
  [[nodiscard]] bool initialized() const noexcept { return SUCCEEDED(m_status); }
  [[nodiscard]] bool ready() const noexcept { return SUCCEEDED(m_status) || m_status == RPC_E_CHANGED_MODE; }

 private:
  struct RawStatusTag {};
  ScopedComApartment(const HRESULT status, RawStatusTag) noexcept : m_status(status) {}

  HRESULT m_status = E_FAIL;
};

// Configures process-wide COM default security for WMI/COM callers. Returns
// S_OK when already configured (RPC_E_TOO_LATE) or the failure HRESULT.
[[nodiscard]] inline HRESULT initializeDefaultComSecurity() noexcept {
  const HRESULT hr = CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
  return hr == RPC_E_TOO_LATE ? S_OK : hr;
}

}  // namespace uwf::windows
