// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/storage/WindowsVolumeRepository.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <exception>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <system_error>

#include "application/operations/contracts/OperationError.h"
#include "domain/uwf/policies/UwfConstraints.h"
#include "foundation/logging/Log.h"
#include "foundation/paths/DriveLetter.h"
#include "foundation/text/StringUtil.h"
#include "infrastructure/uwf/windows/PhysicalVolumeObservation.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/filesystem/paths/VolumePaths.h"
#include "infrastructure/windows/management/ManagementMta.h"
#include "infrastructure/windows/management/wmi/WmiException.h"
#include "infrastructure/windows/management/wmi/WmiRowUtil.h"
#include "infrastructure/windows/management/wmi/WmiRuntime.h"
#include "infrastructure/windows/storage/Win32VolumeInventory.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows {
namespace {
using core::VolumeSupport;
void checkCanceled(const std::stop_token stop) {
  if (stop.stop_requested()) throw app::OperationError(std::make_error_code(std::errc::operation_canceled), "Volume inventory canceled");
}
constexpr unsigned fixedLocalDriveType = DRIVE_FIXED;
VolumeSupport supportFor(const unsigned driveType, const std::optional<std::uint64_t> bytes, const std::string& fileSystem) {
  if (driveType != fixedLocalDriveType) return VolumeSupport::NotFixedLocalDisk;
  if (bytes && *bytes > core::kMaxProtectedVolumeBytes) return VolumeSupport::ExceedsMaxSize;
  const auto fs = toUpperAscii(fileSystem);
  return std::ranges::find(core::kFullySupportedFileSystems, fs) == core::kFullySupportedFileSystems.end() ? VolumeSupport::FileSystemLimited
                                                                                                           : VolumeSupport::Supported;
}

std::string failureText(std::exception_ptr failure);
core::PhysicalVolumeFacts readPhysical(const std::string& volume, const std::stop_token stop) { return readPhysicalVolumeFacts(volume, stop); }

std::vector<core::VolumeInfo> observePhysicalVolumes(std::vector<core::VolumeInfo> volumes, const PhysicalVolumeReader& read, const std::stop_token stop) {
  for (auto& volume : volumes) {
    checkCanceled(stop);
    volume.physical = {};
    if (volume.support == VolumeSupport::NotFixedLocalDisk) {
      volume.physical.fixedMedia = false;
      continue;
    }
    if (volume.volumeName.empty()) continue;
    try {
      volume.physical = read(volume.volumeName, stop);
    } catch (...) {
      checkCanceled(stop);
      // Retain inaccessible volumes as Unknown so existing membership remains
      // manageable without granting permission for new registration.
      UWF_LOG_W("volume") << "physical volume admission unavailable: volume=" << volume.volumeName << " error=" << failureText(std::current_exception());
    }
  }
  return volumes;
}

void logVolumeFailure(const std::string& drive, const char* field, const DWORD error) {
  UWF_LOG_W("volume") << "volume inventory unavailable: drive=" << drive << " field=" << field << " error=" << error;
}

std::string decodeVolumeField(const wchar_t* value, const std::string& drive, const char* field) {
  try {
    return wideToUtf8(value);
  } catch (const WindowsSystemError& error) {
    logVolumeFailure(drive, field, static_cast<DWORD>(error.code().value()));
    return {};
  }
}
}  // namespace

std::vector<core::VolumeInfo> readWin32Inventory(const Win32VolumeQueries& queries, const std::stop_token stop) {
  checkCanceled(stop);
  const auto drives = queries.logicalDrives();
  if (!drives) throw WindowsSystemError(GetLastError(), "enumerate logical drives");
  std::vector<core::VolumeInfo> result;
  constexpr unsigned alphabetSize = 26;
  for (unsigned index = 0; index < alphabetSize; ++index) {
    if ((drives & (DWORD{1} << index)) == 0) continue;
    checkCanceled(stop);
    const std::wstring root{static_cast<wchar_t>(L'A' + index), L':', L'\\'};
    const auto type = queries.driveType(root.c_str());
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
    core::VolumeInfo volume;
    volume.driveLetter = wideToUtf8(std::wstring_view(root).substr(0, 2));
    std::array<wchar_t, MAX_PATH + 1> label{}, fileSystem{}, name{};
    if (queries.information(root.c_str(), label.data(), static_cast<DWORD>(label.size()), nullptr, nullptr, nullptr, fileSystem.data(),
                            static_cast<DWORD>(fileSystem.size()))) {
      volume.label = decodeVolumeField(label.data(), volume.driveLetter, "label");
      volume.fileSystem = decodeVolumeField(fileSystem.data(), volume.driveLetter, "filesystem");
    } else {
      const auto error = GetLastError();
      // Empty removable readers remain visible, like nullable WMI metadata.
      if (type == DRIVE_REMOVABLE && error == ERROR_NOT_READY) {
        volume.support = VolumeSupport::NotFixedLocalDisk;
        result.push_back(std::move(volume));
        continue;
      }
      logVolumeFailure(volume.driveLetter, "metadata", error);
    }
    ULARGE_INTEGER total{}, free{};
    if (queries.capacity(root.c_str(), nullptr, &total, &free)) {
      volume.totalBytes = total.QuadPart;
      volume.freeBytes = free.QuadPart;
    } else {
      logVolumeFailure(volume.driveLetter, "capacity", GetLastError());
    }
    if (queries.volumeName(root.c_str(), name.data(), static_cast<DWORD>(name.size()))) {
      volume.volumeName = wideToUtf8(name.data());
    } else {
      // Mappings such as SUBST remain visible without a physical GUID.
      const auto error = GetLastError();
      if (error != ERROR_INVALID_PARAMETER && error != ERROR_INVALID_NAME && error != ERROR_INVALID_FUNCTION && error != ERROR_NOT_SUPPORTED &&
          error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
        volume.identityReadFailed = true;
        logVolumeFailure(volume.driveLetter, "identity", error);
      }
    }
    volume.support = supportFor(type, volume.totalBytes, volume.fileSystem);
    result.push_back(std::move(volume));
  }
  return result;
}

namespace {
std::string failureText(const std::exception_ptr failure) {
  try {
    std::rethrow_exception(failure);
  } catch (const std::exception& error) {
    return error.what();
  } catch (...) {
    return "Unknown volume inventory failure";
  }
}
std::string readNullableString(const wmi::WmiRow& row, const char* field) {
  const auto it = row.find(field);
  if (it == row.end()) throw wmi::WmiDecodeError("decode disk inventory", std::format("field '{}' is missing", field));
  return it->second.isValid() ? wmi::row::requireString(row, field) : std::string{};
}

std::optional<std::uint64_t> readNullableUInt64(const wmi::WmiRow& row, const char* field) {
  const auto it = row.find(field);
  if (it == row.end()) throw wmi::WmiDecodeError("decode disk inventory", std::format("field '{}' is missing", field));
  if (!it->second.isValid()) return std::nullopt;
  return wmi::row::requireUInt64(row, field);
}

std::vector<core::VolumeInfo> readInventory(wmi::WmiOperations& cim, const std::stop_token stop) {
  std::vector<core::VolumeInfo> out;
  checkCanceled(stop);
  cim.ensureConnected();

  checkCanceled(stop);
  const auto rows =
      cim.query("SELECT DeviceID, FileSystem, VolumeName, Size, FreeSpace, DriveType FROM Win32_LogicalDisk WHERE DriveType = 2 OR DriveType = 3", stop);

  // Join display inventory by drive letter. Win32_Volume.DeviceID is an
  // extended volume path; UWF provider instance keys remain independently scoped.
  checkCanceled(stop);
  const auto volRows = cim.query("SELECT DeviceID, DriveLetter FROM Win32_Volume", stop);
  std::map<std::string, std::string> driveToGuid;
  for (const auto& v : volRows) {
    const auto driveIt = v.find("DriveLetter");
    if (driveIt == v.end()) {
      throw wmi::WmiDecodeError("decode Win32_Volume", "field 'DriveLetter' is missing");
    }
    if (!driveIt->second.isValid()) continue;  // Letterless volumes have no logical-drive mapping.
    const auto driveLetter = wmi::row::requireString(v, "DriveLetter", wmi::row::EmptyString::Reject);
    const auto deviceId = wmi::row::requireString(v, "DeviceID", wmi::row::EmptyString::Reject);
    const auto normalizedDrive = drive::normalize(driveLetter);
    if (normalizedDrive.empty()) {
      throw wmi::WmiDecodeError("decode Win32_Volume", std::format("invalid DriveLetter: {}", driveLetter));
    }
    if (!driveToGuid.emplace(normalizedDrive, deviceId).second) {
      throw wmi::WmiProtocolError("decode Win32_Volume", std::format("duplicate volume mapping for {}", normalizedDrive));
    }
  }

  std::set<std::string> logicalDrives;
  for (const auto& r : rows) {
    const auto deviceId = wmi::row::requireString(r, "DeviceID", wmi::row::EmptyString::Reject);
    const auto driveType = wmi::row::requireInt(r, "DriveType");

    core::VolumeInfo d;
    d.driveLetter = drive::normalize(deviceId);
    if (d.driveLetter.empty()) {
      throw wmi::WmiDecodeError("decode Win32_LogicalDisk", std::format("invalid DeviceID: {}", deviceId));
    }
    if (!logicalDrives.emplace(d.driveLetter).second) {
      throw wmi::WmiProtocolError("decode Win32_LogicalDisk", std::format("duplicate logical disk row for {}", d.driveLetter));
    }
    d.fileSystem = readNullableString(r, "FileSystem");
    d.label = readNullableString(r, "VolumeName");
    d.totalBytes = readNullableUInt64(r, "Size");
    d.freeBytes = readNullableUInt64(r, "FreeSpace");
    if (auto it = driveToGuid.find(d.driveLetter); it != driveToGuid.end()) {
      d.volumeName = it->second;
    }

    d.support = supportFor(static_cast<unsigned>(driveType), d.totalBytes, d.fileSystem);
    out.push_back(std::move(d));
  }
  return out;
}

class WindowsVolumeRepository final : public app::VolumeRepository {
 public:
  WindowsVolumeRepository(VolumeInventoryReader inventory, VolumeInventoryReader fallback, PhysicalVolumeReader physical = {})
      : m_inventory(std::move(inventory)), m_fallback(std::move(fallback)), m_physical(physical ? std::move(physical) : PhysicalVolumeReader{readPhysical}) {}
  std::vector<core::VolumeInfo> read(const std::stop_token stop) const override {
    checkCanceled(stop);
    std::vector<core::VolumeInfo> volumes;
    try {
      volumes = m_inventory(stop);
    } catch (...) {
      checkCanceled(stop);
      if (!m_fallback) throw;
      const auto primary = failureText(std::current_exception());
      UWF_LOG_W("volume") << "WMI inventory failed; reading independent volume inventory: error=" << primary;
      try {
        volumes = m_fallback(stop);
      } catch (...) {
        checkCanceled(stop);
        throw app::OperationError(std::make_error_code(std::errc::io_error),
                                  "WMI volume inventory: " + primary + "\nFallback volume inventory: " + failureText(std::current_exception()));
      }
    }
    auto result = observePhysicalVolumes(std::move(volumes), m_physical, stop);
    checkCanceled(stop);
    return result;
  }
  std::string driveForPath(const std::string& path) const override { return drive::fromPath(path); }
  std::vector<std::string> mountedPaths(const std::string& volume) const override { return drive::mountedPaths(volume); }
  std::vector<std::string> mountedLetters(const std::string& volume) const override { return drive::mountedLetters(volume); }
  std::string systemDrive() const override { return drive::systemLetter(); }

 private:
  VolumeInventoryReader m_inventory;
  VolumeInventoryReader m_fallback;
  PhysicalVolumeReader m_physical;
};
}  // namespace
std::shared_ptr<app::VolumeRepository> windowsVolumeRepository(wmi::WmiOperations& inventory, VolumeInventoryReader fallback, PhysicalVolumeReader physical) {
  return std::make_shared<WindowsVolumeRepository>([session = inventory.threadAccessor()](std::stop_token stop) { return readInventory(session(), stop); },
                                                   std::move(fallback), std::move(physical));
}
std::shared_ptr<app::VolumeRepository> systemVolumeRepository() {
  static const auto repository = std::make_shared<WindowsVolumeRepository>(
      [](std::stop_token stop) { return managementMtaExecutor()->invoke([stop] { return readInventory(wmi::cimv2WmiSession(), stop); }); },
      [](std::stop_token stop) { return readWin32Inventory({}, stop); });
  return repository;
}
}  // namespace uwf::windows
