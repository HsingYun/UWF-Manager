// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/uwf/windows/PhysicalVolumeObservation.h"

#include <Windows.h>
#include <winioctl.h>

#include <cstddef>
#include <cstring>
#include <string_view>
#include <vector>

#include "domain/uwf/contracts/Backend.h"
#include "infrastructure/uwf/windows/VolumeDeviceIo.h"

namespace uwf::windows {
namespace {
constexpr std::string_view kSource = "WindowsPhysicalVolume";
constexpr char kCancelMessage[] = "The physical volume observation was canceled";

DWORD readDevice(const HANDLE device, const DWORD code, void* const input, const DWORD inputBytes, void* const output, const DWORD outputBytes,
                 const DWORD minimumBytes, const char* const operation, const std::stop_token stop) {
  DWORD returned = 0;
  (void)queryDeviceIoctl(device, code, input, inputBytes, output, outputBytes, minimumBytes, kSource, operation, stop, kCancelMessage, true, &returned);
  return returned;
}

bool ineligibleMediaError(const compat::Error& error) {
  if (error.failure().diagnostics.empty()) return false;
  const auto code = error.failure().diagnostics.front().code;
  return code == HRESULT_FROM_WIN32(ERROR_NOT_READY) || code == HRESULT_FROM_WIN32(ERROR_INVALID_FUNCTION);
}
}  // namespace

core::PhysicalVolumeFacts readPhysicalVolumeFacts(const std::string& volume, const std::stop_token stop, UniqueHandle* const openedDevice) {
  if (openedDevice) openedDevice->reset();
  checkDeviceObservationCanceled(stop, kCancelMessage);
  const auto path = volumeDeviceObjectPath(volume, "A physical volume observation requires an exact GUID");
  UniqueHandle device;
  try {
    device = openReadOnlyDevice(path, kSource, "open physical volume", stop, kCancelMessage);
    DISK_GEOMETRY_EX geometry{};
    (void)readDevice(device.get(), IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &geometry, sizeof(geometry), offsetof(DISK_GEOMETRY_EX, Data),
                     "read volume media type", stop);
    if (geometry.Geometry.MediaType != FixedMedia) return {false, {}};
  } catch (const compat::Error& error) {
    if (ineligibleMediaError(error)) return {false, {}};
    throw;
  }
  try {
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    STORAGE_DESCRIPTOR_HEADER header{};
    (void)readDevice(device.get(), IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &header, sizeof(header), sizeof(header),
                     "read volume storage descriptor header", stop);
    constexpr DWORD minimumDescriptor = offsetof(STORAGE_DEVICE_DESCRIPTOR, BusType) + sizeof(STORAGE_BUS_TYPE);
    constexpr DWORD maximumDescriptor = 1024 * 1024;
    if (header.Size < minimumDescriptor || header.Size > maximumDescriptor)
      failDeviceProtocolError(kSource, "read volume storage descriptor", "The storage descriptor size is invalid");
    std::vector<std::byte> descriptor(header.Size);
    const auto returned = readDevice(device.get(), IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), descriptor.data(), header.Size, minimumDescriptor,
                                     "read volume storage descriptor", stop);
    STORAGE_DEVICE_DESCRIPTOR fields{};
    std::memcpy(&fields, descriptor.data(), minimumDescriptor);
    if (fields.Size < minimumDescriptor || fields.Size > returned)
      failDeviceProtocolError(kSource, "read volume storage descriptor", "The storage descriptor is truncated");
    // UWF excludes only USB and Storage Spaces buses, treating unknown or newer
    // successfully observed bus types as eligible.
    const bool supportedBus = fields.BusType != BusTypeUsb && fields.BusType != BusTypeSpaces;
    if (supportedBus && openedDevice) *openedDevice = std::move(device);
    return {true, supportedBus};
  } catch (const compat::Error& error) {
    if (ineligibleMediaError(error)) return {true, false};
    throw;
  }
}
}  // namespace uwf::windows
