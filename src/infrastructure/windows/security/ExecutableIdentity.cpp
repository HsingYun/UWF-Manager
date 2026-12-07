// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/security/ExecutableIdentity.h"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <iterator>

#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/filesystem/WindowsFileSystem.h"
#include "infrastructure/windows/resources/UniqueHandle.h"

namespace uwf::windows {
namespace {
// Includes the NUL terminator within the Win32 extended-length path capacity.
constexpr std::size_t kExtendedPathCapacity = 32768;

std::wstring queryProcessImagePath(const HANDLE process, DWORD* const outError) {
  if (outError) *outError = ERROR_SUCCESS;
  if (!process) {
    if (outError) *outError = ERROR_INVALID_HANDLE;
    return {};
  }
  wchar_t stackBuffer[MAX_PATH]{};
  DWORD length = static_cast<DWORD>(std::size(stackBuffer));
  if (QueryFullProcessImageNameW(process, 0, stackBuffer, &length)) return std::wstring(stackBuffer, length);
  DWORD error = GetLastError();
  if (error != ERROR_INSUFFICIENT_BUFFER) {
    if (outError) *outError = error;
    return {};
  }
  for (std::size_t capacity = MAX_PATH * 2; capacity <= kExtendedPathCapacity; capacity = std::min(capacity * 2, kExtendedPathCapacity)) {
    std::wstring path(capacity, L'\0');
    length = static_cast<DWORD>(path.size());
    if (QueryFullProcessImageNameW(process, 0, path.data(), &length)) {
      path.resize(length);
      return path;
    }
    error = GetLastError();
    if (error != ERROR_INSUFFICIENT_BUFFER || capacity == kExtendedPathCapacity) break;
  }
  if (outError) *outError = error;
  return {};
}

bool sameFileIndex64(const HANDLE left, const HANDLE right) noexcept {
  BY_HANDLE_FILE_INFORMATION leftInfo{};
  BY_HANDLE_FILE_INFORMATION rightInfo{};
  if (!GetFileInformationByHandle(left, &leftInfo) || !GetFileInformationByHandle(right, &rightInfo)) return false;
  return leftInfo.dwVolumeSerialNumber == rightInfo.dwVolumeSerialNumber && leftInfo.nFileIndexHigh == rightInfo.nFileIndexHigh &&
         leftInfo.nFileIndexLow == rightInfo.nFileIndexLow;
}
}  // namespace

std::wstring processImagePath(const HANDLE process) { return queryProcessImagePath(process, nullptr); }

std::wstring currentExecutablePath() {
  DWORD error = ERROR_SUCCESS;
  auto path = queryProcessImagePath(GetCurrentProcess(), &error);
  if (path.empty()) throw WindowsSystemError(error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error, "read current executable path");
  return path;
}

bool sameFile(const std::wstring& leftPath, const std::wstring& rightPath) {
  try {
    const DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const auto exactLeft = winfs::extendedPath(std::filesystem::path(leftPath));
    const auto exactRight = winfs::extendedPath(std::filesystem::path(rightPath));
    const UniqueHandle left(CreateFileW(exactLeft.c_str(), FILE_READ_ATTRIBUTES, sharing, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    const UniqueHandle right(CreateFileW(exactRight.c_str(), FILE_READ_ATTRIBUTES, sharing, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!left.valid() || !right.valid()) return false;
    FILE_ID_INFO leftInfo{};
    FILE_ID_INFO rightInfo{};
    const auto isUnsupportedFileId = [](const DWORD error) {
      return error == ERROR_INVALID_PARAMETER || error == ERROR_NOT_SUPPORTED || error == ERROR_INVALID_FUNCTION;
    };
    if (!GetFileInformationByHandleEx(left.get(), FileIdInfo, &leftInfo, sizeof(leftInfo))) {
      return isUnsupportedFileId(GetLastError()) ? sameFileIndex64(left.get(), right.get()) : false;
    }
    if (!GetFileInformationByHandleEx(right.get(), FileIdInfo, &rightInfo, sizeof(rightInfo))) {
      return isUnsupportedFileId(GetLastError()) ? sameFileIndex64(left.get(), right.get()) : false;
    }
    return leftInfo.VolumeSerialNumber == rightInfo.VolumeSerialNumber &&
           std::equal(std::begin(leftInfo.FileId.Identifier), std::end(leftInfo.FileId.Identifier), std::begin(rightInfo.FileId.Identifier));
  } catch (const std::exception&) {
    return false;
  }
}
}  // namespace uwf::windows
