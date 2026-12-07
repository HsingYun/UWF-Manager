// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/uwf/windows/VolumeDeviceIo.h"

#include "domain/uwf/contracts/Backend.h"
#include "infrastructure/uwf/errors/WindowsUwfError.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows {
void checkDeviceObservationCanceled(const std::stop_token stop, const char* const message) {
  if (stop.stop_requested()) throw compat::Error({compat::ErrorKind::Canceled, compat::Effect::None, message, {}});
}

[[noreturn]] void failDeviceWindowsError(const std::string_view source, const DWORD error, const char* const operation) {
  const auto detail = windowsErrorMessage(error);
  throw compat::Error({classifyWindowsUwfError(error, WindowsUwfErrorContext::Observation).value_or(compat::ErrorKind::Failed),
                       compat::Effect::None,
                       detail,
                       {{std::string(source), operation, static_cast<std::int64_t>(HRESULT_FROM_WIN32(error)), detail}}});
}

[[noreturn]] void failDeviceProtocolError(const std::string_view source, const char* const operation, const char* const detail) {
  throw compat::Error({compat::ErrorKind::Protocol, compat::Effect::None, detail, {{std::string(source), operation, 0, detail}}});
}

std::wstring volumeDeviceObjectPath(const std::string& volume, const char* const invalidMessage) {
  const auto identity = compat::parseVolumeId(volume);
  if (!identity) throw compat::Error({compat::ErrorKind::InvalidArgument, compat::Effect::None, invalidMessage, {}});
  auto path = utf8ToWide(compat::volumePath(*identity));
  path.pop_back();  // Address the volume device rather than its root directory.
  return path;
}

UniqueHandle openReadOnlyDevice(const std::wstring& path, const std::string_view source, const char* const operation, const std::stop_token stop,
                                const char* const cancelMessage) {
  checkDeviceObservationCanceled(stop, cancelMessage);
  UniqueHandle device(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!device.valid()) failDeviceWindowsError(source, GetLastError(), operation);
  return device;
}

DWORD queryDeviceIoctl(const HANDLE device, const DWORD code, void* const input, const DWORD inputBytes, void* const output, const DWORD outputBytes,
                       const DWORD minimumBytes, const std::string_view source, const char* const operation, const std::stop_token stop,
                       const char* const cancelMessage, const bool throwOnWin32Error, DWORD* const returnedBytes) {
  checkDeviceObservationCanceled(stop, cancelMessage);
  DWORD returned = 0;
  const DWORD error = DeviceIoControl(device, code, input, inputBytes, output, outputBytes, &returned, nullptr) ? ERROR_SUCCESS : GetLastError();
  checkDeviceObservationCanceled(stop, cancelMessage);
  if (error != ERROR_SUCCESS) {
    if (throwOnWin32Error) failDeviceWindowsError(source, error, operation);
    return error;
  }
  if (returned < minimumBytes || returned > outputBytes) failDeviceProtocolError(source, operation, "The device returned an incomplete or invalid observation");
  if (returnedBytes) *returnedBytes = returned;
  return ERROR_SUCCESS;
}
}  // namespace uwf::windows
