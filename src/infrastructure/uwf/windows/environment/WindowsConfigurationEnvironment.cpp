// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/uwf/windows/environment/WindowsConfigurationEnvironment.h"

#include <windows.h>

#include <array>

#include "infrastructure/uwf/windows/RuntimeAdmissionFacts.h"
#include "infrastructure/uwf/windows/WindowsVolumeProtectionInventory.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/registry/RegistryKey.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/security/TokenSecurity.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows {
namespace {
bool hasHiberFile() {
  std::array<wchar_t, MAX_PATH> path{};
  const DWORD length = ExpandEnvironmentStringsW(L"%SystemDrive%\\hiberfil.sys", path.data(), static_cast<DWORD>(path.size()));
  if (!length) throw WindowsSystemError(GetLastError(), "Resolve the hibernation file path");
  if (length > path.size()) throw WindowsSystemError(ERROR_INSUFFICIENT_BUFFER, "Resolve the hibernation file path");
  WIN32_FIND_DATAW data{};
  const UniqueFindHandle found(FindFirstFileW(path.data(), &data));
  if (!found.valid()) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return false;
    throw WindowsSystemError(error, "Inspect hibernation file");
  }
  return true;
}
std::string systemVolumeIdentity() {
  std::array<wchar_t, MAX_PATH> root{};
  const DWORD length = ExpandEnvironmentStringsW(L"%SystemDrive%\\", root.data(), static_cast<DWORD>(root.size()));
  if (!length) throw WindowsSystemError(GetLastError(), "Resolve the system drive");
  if (length > root.size()) throw WindowsSystemError(ERROR_INSUFFICIENT_BUFFER, "Resolve the system drive");
  std::array<wchar_t, MAX_PATH> volume{};
  if (!GetVolumeNameForVolumeMountPointW(root.data(), volume.data(), static_cast<DWORD>(volume.size())))
    throw WindowsSystemError(GetLastError(), "Resolve the system volume identity");
  return wideToUtf8(volume.data());
}
std::uint32_t currentControlSet() {
  const auto current = regkey::readDword("HKEY_LOCAL_MACHINE\\SYSTEM\\Select", "Current");
  if (!current) throw std::runtime_error("The current registry control set is unavailable");
  return *current;
}
}  // namespace
compat::UwfStateEnvironment windowsConfigurationEnvironment() {
  return {.isAdministrator = &isCurrentProcessElevatedAdministratorCached,
          .hiberFileExists = &hasHiberFile,
          .systemVolumeId = &systemVolumeIdentity,
          .romDisposition = &readRomDisposition,
          .hormVolumeProtection = &readHormVolumeProtection,
          .capturedSettingsAvailable = &readCapturedSettingsAvailable,
          .shutdownPrivilegeAvailable = &readShutdownPrivilegeAvailable,
          .servicingAdmission = &readServicingAdmission,
          .volumeProtectionInventory = &readVolumeProtectionInventory,
          .currentControlSet = &currentControlSet};
}
}  // namespace uwf::windows
