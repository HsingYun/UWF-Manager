// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/filesystem/WindowsFileSystem.h"

// clang-format off
#include <windows.h>
#include <objbase.h>
// clang-format on

#include <algorithm>
#include <array>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "foundation/logging/Log.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::winfs {
namespace {
constexpr std::size_t kTransferBufferSize = 64 * 1024;
constexpr std::int64_t kWindowsEpochOffsetMilliseconds = 11644473600000;
constexpr std::uint64_t kFileTimeTicksPerMillisecond = 10000;

bool missing(const DWORD error) { return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND; }
FileIoResult failure(const FileIoFailure stage, const DWORD error) { return {stage, {static_cast<int>(error), std::system_category()}}; }

EntryMetadata entryMetadata(const DWORD attributes, const DWORD tag, const DWORD highSize, const DWORD lowSize, const FILETIME modified) {
  const auto ticks = (static_cast<std::uint64_t>(modified.dwHighDateTime) << 32) | modified.dwLowDateTime;
  return {(attributes & FILE_ATTRIBUTE_DIRECTORY) != 0, (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && IsReparseTagNameSurrogate(tag) != 0,
          (static_cast<std::uint64_t>(highSize) << 32) | lowSize,
          std::chrono::milliseconds{static_cast<std::int64_t>(ticks / kFileTimeTicksPerMillisecond) - kWindowsEpochOffsetMilliseconds}};
}

struct PendingFile {
  std::wstring path;
  ~PendingFile() {
    if (!path.empty()) DeleteFileW(path.c_str());
  }
};
bool hasDotPathSegment(const std::wstring_view path) {
  std::size_t pos = 0;
  while (pos < path.size()) {
    const std::size_t next = path.find(L'\\', pos);
    const std::wstring_view segment = next == std::wstring_view::npos ? path.substr(pos) : path.substr(pos, next - pos);
    if (segment == L"." || segment == L"..") return true;
    if (next == std::wstring_view::npos) break;
    pos = next + 1;
  }
  return false;
}

bool isDriveAbsolute(const std::wstring_view path) {
  return path.size() >= 3 && ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) && path[1] == L':' && path[2] == L'\\';
}
}  // namespace

std::filesystem::path extendedPath(const std::filesystem::path& path) {
  auto native = path.native();
  if (native.empty()) throw std::invalid_argument("file-system path is empty");
  if (native.find(L'\0') != std::wstring::npos) throw std::invalid_argument("file-system path contains an embedded NUL");
  std::replace(native.begin(), native.end(), L'/', L'\\');
  if (native.starts_with(LR"(\\?\)") || native.starts_with(LR"(\\.\)")) return native;
  // Preserve the UNC introducer while collapsing separators in ordinary DOS paths.
  auto next = native.begin() + (native.starts_with(LR"(\\)") ? 1 : 0);
  const auto first = next;
  for (auto read = next; read != native.end(); ++read) {
    if (*read == L'\\' && next != first && *(next - 1) == L'\\') continue;
    *next++ = *read;
  }
  native.erase(next, native.end());

  // Preserve literal trailing spaces and dots on already-absolute paths without
  // dot segments; GetFullPathNameW silently trims trailing spaces/dots.
  if (!hasDotPathSegment(native)) {
    if (isDriveAbsolute(native)) return LR"(\\?\)" + native;
    if (native.starts_with(LR"(\\)") && native.size() > 2 && native[2] != L'\\') return LR"(\\?\UNC\)" + native.substr(2);
  }

  // Canonicalize relative paths, drive-relative paths (e.g. C:foo), and dot segments.
  const DWORD required = GetFullPathNameW(native.c_str(), 0, nullptr, nullptr);
  if (required == 0) throw windows::WindowsSystemError(GetLastError(), "resolve full Windows file-system path");
  std::wstring full(required, L'\0');
  const DWORD written = GetFullPathNameW(native.c_str(), required, full.data(), nullptr);
  if (written >= required) throw windows::WindowsSystemError(ERROR_INSUFFICIENT_BUFFER, "resolve full Windows file-system path");
  if (written == 0) {
    throw windows::WindowsSystemError(GetLastError(), "resolve full Windows file-system path");
  }
  full.resize(written);
  std::replace(full.begin(), full.end(), L'/', L'\\');
  if (full.starts_with(LR"(\\?\)") || full.starts_with(LR"(\\.\)")) return full;
  if (full.starts_with(LR"(\\)")) return LR"(\\?\UNC\)" + full.substr(2);
  if (isDriveAbsolute(full)) return LR"(\\?\)" + full;
  throw std::invalid_argument("file-system path cannot be resolved to an absolute Windows object");
}

std::optional<EntryMetadata> metadata(const std::filesystem::path& path) {
  const auto extended = extendedPath(path);
  const windows::UniqueHandle handle(CreateFileW(extended.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!handle.valid()) {
    const DWORD error = GetLastError();
    if (missing(error)) return std::nullopt;
    if (error == ERROR_SHARING_VIOLATION) {
      // Kernel-locked system files (e.g. pagefile.sys) deny CreateFileW even for
      // FILE_READ_ATTRIBUTES; allow a non-reparse fallback without guessing tags.
      WIN32_FILE_ATTRIBUTE_DATA data{};
      if (!GetFileAttributesExW(extended.c_str(), GetFileExInfoStandard, &data)) {
        const DWORD fallbackError = GetLastError();
        if (missing(fallbackError)) return std::nullopt;
        throw windows::WindowsSystemError(fallbackError, "inspect Windows file-system object");
      }
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) throw windows::WindowsSystemError(error, "open reparse point for inspection");
      return entryMetadata(data.dwFileAttributes, 0, data.nFileSizeHigh, data.nFileSizeLow, data.ftLastWriteTime);
    }
    throw windows::WindowsSystemError(error, "inspect Windows file-system object");
  }
  FILE_ATTRIBUTE_TAG_INFO tagInfo{};
  if (!GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &tagInfo, sizeof(tagInfo)))
    throw windows::WindowsSystemError(GetLastError(), "read Windows file attributes and reparse tag");
  FILE_BASIC_INFO basicInfo{};
  if (!GetFileInformationByHandleEx(handle.get(), FileBasicInfo, &basicInfo, sizeof(basicInfo)))
    throw windows::WindowsSystemError(GetLastError(), "read Windows file timestamps");
  FILE_STANDARD_INFO standardInfo{};
  if (!GetFileInformationByHandleEx(handle.get(), FileStandardInfo, &standardInfo, sizeof(standardInfo)))
    throw windows::WindowsSystemError(GetLastError(), "read Windows file size");
  const std::uint64_t size = standardInfo.EndOfFile.QuadPart > 0 ? static_cast<std::uint64_t>(standardInfo.EndOfFile.QuadPart) : 0;
  const FILETIME modified{static_cast<DWORD>(basicInfo.LastWriteTime.LowPart), static_cast<DWORD>(basicInfo.LastWriteTime.HighPart)};
  return entryMetadata(tagInfo.FileAttributes, tagInfo.ReparseTag, static_cast<DWORD>(size >> 32), static_cast<DWORD>(size & 0xffffffffu), modified);
}

EntryType inspect(const std::filesystem::path& path) {
  const auto observed = metadata(path);
  if (!observed) return EntryType::Missing;
  if (observed->nameSurrogate) return EntryType::NameSurrogate;
  return observed->directory ? EntryType::Directory : EntryType::File;
}

void enumerate(const std::filesystem::path& directory, const std::stop_token stop, const EntryVisitor& visit, const SymbolicLinkPolicy symlinks) {
  if (stop.stop_requested()) return;
  const auto observed = metadata(directory);
  if (!observed) throw windows::WindowsSystemError(ERROR_PATH_NOT_FOUND, "enumerate Windows directory");
  if (symlinks == SymbolicLinkPolicy::Reject && observed->nameSurrogate)
    throw windows::WindowsSystemError(ERROR_CANT_RESOLVE_FILENAME, "enumerate Windows directory across a reparse point");
  if (!observed->directory) throw windows::WindowsSystemError(ERROR_DIRECTORY, "enumerate Windows directory");
  WIN32_FIND_DATAW data{};
  const windows::UniqueFindHandle handle(FindFirstFileW((extendedPath(directory) / L"*").c_str(), &data));
  if (!handle.valid()) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND) return;  // An existing empty directory.
    throw windows::WindowsSystemError(error, "enumerate Windows directory");
  }
  while (!stop.stop_requested()) {
    const std::wstring_view name(data.cFileName);
    if (name != L"." && name != L"..")
      visit(directory / name, entryMetadata(data.dwFileAttributes, data.dwReserved0, data.nFileSizeHigh, data.nFileSizeLow, data.ftLastWriteTime));
    if (!FindNextFileW(handle.get(), &data)) {
      const DWORD error = GetLastError();
      if (error == ERROR_NO_MORE_FILES) return;
      throw windows::WindowsSystemError(error, "enumerate Windows directory");
    }
  }
}

void createDirectory(const std::filesystem::path& path) {
  if (!CreateDirectoryW(extendedPath(path).c_str(), nullptr)) throw windows::WindowsSystemError(GetLastError(), "create Windows directory");
}

void rename(const std::filesystem::path& source, const std::filesystem::path& destination) {
  const auto nativeSource = extendedPath(source).native();
  const auto nativeDestination = extendedPath(destination).native();
  if (!MoveFileExW(nativeSource.c_str(), nativeDestination.c_str(), 0)) throw windows::WindowsSystemError(GetLastError(), "rename Windows object");
}

FileIoResult readRegularFileBounded(const std::filesystem::path& path, const std::uint64_t maxBytes, std::optional<std::string>& outBytes,
                                    const SymbolicLinkPolicy symlinks) {
  outBytes.reset();
  const DWORD flags = FILE_ATTRIBUTE_NORMAL | (symlinks == SymbolicLinkPolicy::Reject ? FILE_FLAG_OPEN_REPARSE_POINT : 0u);
  windows::UniqueHandle file(
      CreateFileW(extendedPath(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, flags, nullptr));
  if (!file.valid()) {
    const DWORD error = GetLastError();
    if (missing(error)) return {};
    return failure(FileIoFailure::Open, error);
  }
  if (GetFileType(file.get()) != FILE_TYPE_DISK) return failure(FileIoFailure::Open, ERROR_ACCESS_DENIED);
  FILE_ATTRIBUTE_TAG_INFO tagInfo{};
  if (!GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &tagInfo, sizeof(tagInfo))) return failure(FileIoFailure::Open, GetLastError());
  if ((tagInfo.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) return failure(FileIoFailure::Open, ERROR_ACCESS_DENIED);
  if (symlinks == SymbolicLinkPolicy::Reject && (tagInfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    if (IsReparseTagNameSurrogate(tagInfo.ReparseTag) != 0) return failure(FileIoFailure::Open, ERROR_ACCESS_DENIED);
    // Reopen non-surrogate reparse points (such as WOF-compressed files) by inode
    // on the same handle so filters attach without re-traversing the path.
    FILE_ID_DESCRIPTOR descriptor{};
    descriptor.dwSize = sizeof(descriptor);
    FILE_ID_INFO extendedId{};
    if (GetFileInformationByHandleEx(file.get(), FileIdInfo, &extendedId, sizeof(extendedId))) {
      descriptor.Type = ExtendedFileIdType;
      descriptor.ExtendedFileId = extendedId.FileId;
    } else {
      BY_HANDLE_FILE_INFORMATION handleInfo{};
      if (!GetFileInformationByHandle(file.get(), &handleInfo)) return failure(FileIoFailure::Open, GetLastError());
      descriptor.Type = FileIdType;
      descriptor.FileId.LowPart = handleInfo.nFileIndexLow;
      descriptor.FileId.HighPart = static_cast<LONG>(handleInfo.nFileIndexHigh);
    }
    windows::UniqueHandle reopened(
        OpenFileById(file.get(), &descriptor, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, FILE_ATTRIBUTE_NORMAL));
    if (!reopened.valid()) return failure(FileIoFailure::Open, GetLastError());
    file = std::move(reopened);
  }
  FILE_STANDARD_INFO standardInfo{};
  if (!GetFileInformationByHandleEx(file.get(), FileStandardInfo, &standardInfo, sizeof(standardInfo))) return failure(FileIoFailure::Read, GetLastError());
  if (standardInfo.EndOfFile.QuadPart < 0 || static_cast<std::uint64_t>(standardInfo.EndOfFile.QuadPart) > maxBytes)
    return failure(FileIoFailure::Read, ERROR_FILE_TOO_LARGE);

  std::string bytes;
  bytes.reserve(static_cast<std::size_t>(standardInfo.EndOfFile.QuadPart));
  const std::size_t chunkSize = maxBytes >= kTransferBufferSize ? kTransferBufferSize : static_cast<std::size_t>(maxBytes) + 1;
  std::vector<char> buffer(chunkSize);
  for (;;) {
    DWORD read = 0;
    if (!ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) return failure(FileIoFailure::Read, GetLastError());
    if (read == 0) break;
    if (static_cast<std::uint64_t>(bytes.size()) + read > maxBytes) return failure(FileIoFailure::Read, ERROR_FILE_TOO_LARGE);
    bytes.append(buffer.data(), read);
  }
  outBytes = std::move(bytes);
  return {};
}

std::optional<std::wstring> finalVolumePath(const std::filesystem::path& path) {
  windows::UniqueHandle handle(CreateFileW(extendedPath(path).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                           FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  if (!handle.valid()) return std::nullopt;
  const DWORD needed = GetFinalPathNameByHandleW(handle.get(), nullptr, 0, VOLUME_NAME_GUID);
  if (needed == 0) return std::nullopt;
  std::wstring resolved(needed, L'\0');
  const DWORD written = GetFinalPathNameByHandleW(handle.get(), resolved.data(), needed, VOLUME_NAME_GUID);
  if (written == 0 || written >= needed) return std::nullopt;
  resolved.resize(written);
  return resolved;
}

FileIoResult writeFile(const std::filesystem::path& path, const std::span<const std::byte> bytes, const FilePublication publication) {
  const auto target = extendedPath(path);
  const auto existing = metadata(target);
  if (publication == FilePublication::CreateNew && existing) return failure(FileIoFailure::AlreadyExists, ERROR_FILE_EXISTS);
  if (existing && (existing->directory || existing->nameSurrogate)) return failure(FileIoFailure::Open, ERROR_ACCESS_DENIED);
  GUID identifier{};
  const HRESULT identifierStatus = CoCreateGuid(&identifier);
  if (FAILED(identifierStatus))
    return failure(FileIoFailure::Open, HRESULT_FACILITY(identifierStatus) == FACILITY_WIN32 ? HRESULT_CODE(identifierStatus) : ERROR_GEN_FAILURE);
  std::array<wchar_t, 39> identifierText{};  // Braced GUID plus its terminator.
  if (!StringFromGUID2(identifier, identifierText.data(), static_cast<int>(identifierText.size())))
    return failure(FileIoFailure::Open, ERROR_INSUFFICIENT_BUFFER);
  auto stagingPath = (target.parent_path() / (std::wstring(L".uwf-write-") + identifierText.data() + L".tmp")).native();
  const auto backupPath = (target.parent_path() / (std::wstring(L".uwf-backup-") + identifierText.data() + L".tmp")).native();
  PendingFile staged;
  windows::UniqueHandle file(CreateFileW(stagingPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!file.valid()) return failure(FileIoFailure::Open, GetLastError());
  staged.path = std::move(stagingPath);
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const auto count = static_cast<DWORD>(std::min(bytes.size() - offset, kTransferBufferSize));
    DWORD written = 0;
    if (!WriteFile(file.get(), bytes.data() + offset, count, &written, nullptr)) return failure(FileIoFailure::Write, GetLastError());
    if (!written) return failure(FileIoFailure::Write, ERROR_WRITE_FAULT);
    offset += written;
  }
  if (!FlushFileBuffers(file.get())) return failure(FileIoFailure::Write, GetLastError());
  file.reset();
  const auto tryReplaceWithBackup = [&]() -> DWORD {
    // Recheck target before ReplaceFileW so a racing symlink/reparse point is never followed.
    if (const auto current = metadata(target); current && (current->directory || current->nameSurrogate)) return ERROR_ACCESS_DENIED;
    // Use dwReplaceFlags = 0 so ReplaceFileW strictly preserves target ACLs and
    // metadata on NTFS/ReFS (kernelbase already tolerates STATUS_NOT_SUPPORTED on FAT/exFAT).
    if (ReplaceFileW(target.c_str(), staged.path.c_str(), backupPath.c_str(), 0, nullptr, nullptr)) {
      staged.path.clear();
      (void)DeleteFileW(backupPath.c_str());
      return ERROR_SUCCESS;
    }
    const DWORD error = GetLastError();
    if (error == ERROR_UNABLE_TO_MOVE_REPLACEMENT_2) {
      // The original is now the backup. Do not overwrite a competing publisher.
      if (!MoveFileExW(backupPath.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
        const DWORD restoreError = GetLastError();
        UWF_LOG_E("filesystem") << "Could not restore replaced file; original retained at " << windows::wideToUtf8(backupPath) << " error=" << restoreError;
      }
    }
    return error;
  };

  if (publication == FilePublication::Replace && existing) {
    const DWORD replaceError = tryReplaceWithBackup();
    if (replaceError == ERROR_SUCCESS) return {};
    if (replaceError != ERROR_FILE_NOT_FOUND) return failure(FileIoFailure::Write, replaceError);
  }

  // Publish without MOVEFILE_REPLACE_EXISTING so a concurrently created target
  // file retains its NTFS ACL via ReplaceFileW rather than being clobbered.
  if (!MoveFileExW(staged.path.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) {
      if (publication == FilePublication::CreateNew) return failure(FileIoFailure::AlreadyExists, error);
      const DWORD retryError = tryReplaceWithBackup();
      if (retryError == ERROR_SUCCESS) return {};
      return failure(FileIoFailure::Write, retryError);
    }
    return failure(FileIoFailure::Write, error);
  }
  staged.path.clear();
  return {};
}
}  // namespace uwf::winfs
