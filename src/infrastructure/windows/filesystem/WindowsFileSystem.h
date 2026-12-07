// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <system_error>

namespace uwf::winfs {
[[nodiscard]] std::filesystem::path extendedPath(const std::filesystem::path& path);

struct EntryMetadata {
  bool directory = false;
  bool nameSurrogate = false;
  std::uint64_t size = 0;
  std::chrono::milliseconds modifiedSinceUnixEpoch{};
};

enum class SymbolicLinkPolicy { Reject, Follow };

// Every operation addresses the literal Windows object, including components
// ending in a space or dot. Missing identity is distinct from a failed read.
[[nodiscard]] std::optional<EntryMetadata> metadata(const std::filesystem::path& path);
using EntryVisitor = std::function<void(const std::filesystem::path&, const EntryMetadata&)>;
void enumerate(const std::filesystem::path& directory, std::stop_token stop, const EntryVisitor& visit,
               SymbolicLinkPolicy symlinks = SymbolicLinkPolicy::Reject);
void createDirectory(const std::filesystem::path& path);
void rename(const std::filesystem::path& source, const std::filesystem::path& destination);

enum class FileIoFailure { None, Open, Read, Write, AlreadyExists };
struct FileIoResult {
  FileIoFailure failure = FileIoFailure::None;
  std::error_code error;
};
// Opens the target according to the symbolic link policy, verifies on the
// opened handle that it is a regular disk file within maxBytes, and reads its
// contents. Missing files leave outBytes empty with FileIoFailure::None.
[[nodiscard]] FileIoResult readRegularFileBounded(const std::filesystem::path& path, std::uint64_t maxBytes, std::optional<std::string>& outBytes,
                                                  SymbolicLinkPolicy symlinks = SymbolicLinkPolicy::Reject);
// Resolves the actual backing volume GUID path (\\?\Volume{guid}\...) of an
// existing file or directory by opening it and querying GetFinalPathNameByHandleW,
// following mount points and junctions along the path.
[[nodiscard]] std::optional<std::wstring> finalVolumePath(const std::filesystem::path& path);
enum class FilePublication { Replace, CreateNew };
// Stage in the target's directory, flush, and publish atomically. CreateNew
// never replaces an existing target; Replace preserves its security metadata.
[[nodiscard]] FileIoResult writeFile(const std::filesystem::path& path, std::span<const std::byte> bytes, FilePublication publication);

// Name surrogates redirect traversal. Other tags, including WOF compression,
// retain the identity of the file or directory.
enum class EntryType {
  Missing,
  File,
  Directory,
  NameSurrogate,
};

// Only explicit path absence returns Missing; invalid paths and query failures throw.
[[nodiscard]] EntryType inspect(const std::filesystem::path& path);

}  // namespace uwf::winfs
