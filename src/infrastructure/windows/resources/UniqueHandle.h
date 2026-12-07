// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <windows.h>

#include <utility>

namespace uwf::windows {

template <typename Handle, typename Policy>
class UniqueResource final {
 public:
  explicit UniqueResource(Handle handle = Policy::invalid()) noexcept : m_handle(handle) {}
  ~UniqueResource() noexcept { reset(); }
  UniqueResource(const UniqueResource&) = delete;
  UniqueResource& operator=(const UniqueResource&) = delete;
  UniqueResource(UniqueResource&& other) noexcept : m_handle(std::exchange(other.m_handle, Policy::invalid())) {}
  UniqueResource& operator=(UniqueResource&& other) noexcept {
    if (this != &other) {
      reset();
      m_handle = std::exchange(other.m_handle, Policy::invalid());
    }
    return *this;
  }

  void reset(Handle handle = Policy::invalid()) noexcept {
    if (handle == m_handle) return;
    if (valid()) Policy::close(m_handle);
    m_handle = handle;
  }
  [[nodiscard]] Handle release() noexcept { return std::exchange(m_handle, Policy::invalid()); }
  [[nodiscard]] Handle get() const noexcept { return m_handle; }
  [[nodiscard]] Handle* put() noexcept {
    reset();
    return &m_handle;
  }
  [[nodiscard]] bool valid() const noexcept { return Policy::isValid(m_handle); }
  [[nodiscard]] explicit operator bool() const noexcept { return valid(); }

 private:
  Handle m_handle = Policy::invalid();
};

struct HandleClosePolicy final {
  static constexpr HANDLE invalid() noexcept { return nullptr; }
  static bool isValid(HANDLE handle) noexcept { return handle && handle != INVALID_HANDLE_VALUE; }
  static void close(HANDLE handle) noexcept { static_cast<void>(CloseHandle(handle)); }
};

struct FindClosePolicy final {
  static HANDLE invalid() noexcept { return INVALID_HANDLE_VALUE; }
  static bool isValid(HANDLE handle) noexcept { return handle && handle != INVALID_HANDLE_VALUE; }
  static void close(HANDLE handle) noexcept { static_cast<void>(FindClose(handle)); }
};

struct FindVolumeClosePolicy final {
  static HANDLE invalid() noexcept { return INVALID_HANDLE_VALUE; }
  static bool isValid(HANDLE handle) noexcept { return handle && handle != INVALID_HANDLE_VALUE; }
  static void close(HANDLE handle) noexcept { static_cast<void>(FindVolumeClose(handle)); }
};

struct RegKeyClosePolicy final {
  static constexpr HKEY invalid() noexcept { return nullptr; }
  static constexpr bool isValid(HKEY handle) noexcept { return handle != nullptr; }
  static void close(HKEY handle) noexcept { static_cast<void>(RegCloseKey(handle)); }
};

struct ServiceHandleClosePolicy final {
  static constexpr SC_HANDLE invalid() noexcept { return nullptr; }
  static constexpr bool isValid(SC_HANDLE handle) noexcept { return handle != nullptr; }
  static void close(SC_HANDLE handle) noexcept { static_cast<void>(CloseServiceHandle(handle)); }
};

template <auto Closer, typename Handle = void*>
struct FunctionClosePolicy final {
  static constexpr Handle invalid() noexcept { return nullptr; }
  static constexpr bool isValid(Handle handle) noexcept { return handle != nullptr; }
  static void close(Handle handle) noexcept { static_cast<void>(Closer(handle)); }
};

using UniqueHandle = UniqueResource<HANDLE, HandleClosePolicy>;
using UniqueFindHandle = UniqueResource<HANDLE, FindClosePolicy>;
using UniqueVolumeFindHandle = UniqueResource<HANDLE, FindVolumeClosePolicy>;
using UniqueRegKey = UniqueResource<HKEY, RegKeyClosePolicy>;
using UniqueServiceHandle = UniqueResource<SC_HANDLE, ServiceHandleClosePolicy>;

template <auto Closer, typename Handle = void*>
using UniqueWin32Resource = UniqueResource<Handle, FunctionClosePolicy<Closer, Handle>>;

template <typename T = void>
using LocalMemory = UniqueWin32Resource<&LocalFree, T*>;

}  // namespace uwf::windows
