// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <Windows.h>

#include <stop_token>
#include <string>
#include <string_view>

#include "infrastructure/windows/resources/UniqueHandle.h"

namespace uwf::windows {
void checkDeviceObservationCanceled(std::stop_token stop, const char* message);

[[noreturn]] void failDeviceWindowsError(std::string_view source, DWORD error, const char* operation);
[[noreturn]] void failDeviceProtocolError(std::string_view source, const char* operation, const char* detail);

[[nodiscard]] std::wstring volumeDeviceObjectPath(const std::string& volume, const char* invalidMessage);
[[nodiscard]] UniqueHandle openReadOnlyDevice(const std::wstring& path, std::string_view source, const char* operation, std::stop_token stop,
                                              const char* cancelMessage);
[[nodiscard]] DWORD queryDeviceIoctl(HANDLE device, DWORD code, void* input, DWORD inputBytes, void* output, DWORD outputBytes, DWORD minimumBytes,
                                     std::string_view source, const char* operation, std::stop_token stop, const char* cancelMessage,
                                     bool throwOnWin32Error = true, DWORD* returnedBytes = nullptr);
}  // namespace uwf::windows
