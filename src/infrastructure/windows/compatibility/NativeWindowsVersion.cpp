// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/compatibility/NativeWindowsVersion.h"

#include <windows.h>

#include <exception>

#include "foundation/logging/Log.h"
#include "infrastructure/windows/compatibility/WindowsCompatibility.h"
#include "infrastructure/windows/registry/RegistryKey.h"

namespace uwf::windows {

namespace {

NativeWindowsVersion queryNativeWindowsVersion() {
  NativeWindowsVersion result;

  using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  const auto rtlGetVersion = ntdll ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
  OSVERSIONINFOEXW native{};
  native.dwOSVersionInfoSize = sizeof(native);
  if (rtlGetVersion && rtlGetVersion(reinterpret_cast<OSVERSIONINFOW*>(&native)) == 0) {
    result.observed = true;
    result.major = native.dwMajorVersion;
    result.minor = native.dwMinorVersion;
    result.build = native.dwBuildNumber;
    result.workstation = native.wProductType == VER_NT_WORKSTATION;
  }

  try {
    if (const auto ubr = regkey::readDword(windows::kRegPathWindowsCurrentVersion, "UBR")) result.revision = *ubr;
  } catch (const std::exception& error) {
    // Registry update revision is optional; preserve the native version observation if it cannot be read.
    UWF_LOG_W("system") << "Windows version metadata unavailable: value=UBR error=" << error.what();
  }
  return result;
}

}  // namespace

const NativeWindowsVersion& nativeWindowsVersion() {
  static const NativeWindowsVersion version = queryNativeWindowsVersion();
  return version;
}

}  // namespace uwf::windows
