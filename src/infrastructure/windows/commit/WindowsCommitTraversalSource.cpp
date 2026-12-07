// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/commit/WindowsCommitTraversalSource.h"

#include <windows.h>

#include <array>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/paths/PathPolicy.h"
#include "domain/uwf/contracts/Types.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/filesystem/WindowsFileSystem.h"
#include "infrastructure/windows/registry/RegistryKey.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/storage/WindowsVolumeRepository.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows {
namespace {
using app::CommitNode;
using app::CommitNodeVisitor;
using app::CommitTargetKind;

std::size_t volumeRootLength(const std::wstring_view extended) {
  // extendedPath returns a device path. Its first component is the volume,
  // except for UNC paths whose root also contains the server and share.
  auto end = extended.find(L'\\', 4);
  if (extended.size() >= 8 && CompareStringOrdinal(extended.data() + 4, 4, L"UNC\\", 4, TRUE) == CSTR_EQUAL && end != std::wstring_view::npos) {
    end = extended.find(L'\\', end + 1);
    if (end != std::wstring_view::npos) end = extended.find(L'\\', end + 1);
  }
  return end == std::wstring_view::npos ? extended.size() : end + 1;
}

winfs::EntryType inspectWithinVolume(const std::filesystem::path& bound) {
  const auto& absolute = bound.native();
  for (auto end = absolute.find(L'\\', volumeRootLength(absolute)); end != std::wstring::npos; end = absolute.find(L'\\', end + 1)) {
    const auto type = winfs::inspect(absolute.substr(0, end));
    if (type == winfs::EntryType::NameSurrogate || type == winfs::EntryType::Missing) return type;
  }
  return winfs::inspect(bound);
}

std::optional<bool> belongsToVolume(const std::filesystem::path& objectPath, const std::string& volumeId) {
  const auto extended = winfs::extendedPath(objectPath);
  const UniqueHandle handle(CreateFileW(extended.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
  if (!handle.valid()) {
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return std::nullopt;
    throw WindowsSystemError(error, "open selected object to verify its volume");
  }
  const DWORD needed = GetFinalPathNameByHandleW(handle.get(), nullptr, 0, VOLUME_NAME_GUID);
  if (needed == 0) throw WindowsSystemError(GetLastError(), "measure selected object volume path");
  std::wstring finalPath(needed, L'\0');
  const DWORD written = GetFinalPathNameByHandleW(handle.get(), finalPath.data(), needed, VOLUME_NAME_GUID);
  if (written == 0) throw WindowsSystemError(GetLastError(), "read selected object volume path");
  if (written >= needed) throw WindowsSystemError(ERROR_INSUFFICIENT_BUFFER, "read selected object volume path");
  finalPath.resize(written);

  // compat::volumePath already ends with a trailing backslash (\\?\Volume{guid}\).
  const std::wstring expectedPrefix = utf8ToWide(compat::volumePath(volumeId));
  if (finalPath.size() < expectedPrefix.size()) return false;
  return CompareStringOrdinal(finalPath.data(), static_cast<int>(expectedPrefix.size()), expectedPrefix.data(), static_cast<int>(expectedPrefix.size()),
                              TRUE) == CSTR_EQUAL;
}

std::filesystem::path executionPath(const CommitNode& target) {
  return winfs::extendedPath(app::paths::volumeFilePath({target.fileTarget->volumeId, target.fileTarget->relativePath}).toStdWString());
}

class SystemCommitTraversalSource final : public app::CommitTraversalSource {
 public:
  std::string driveLetterForPath(const QString& path) const override { return driveLetterForPath(path, resolveFileTarget(path)); }

  std::string driveLetterForPath(const QString& path, const app::FileCommitTarget& target) const override {
    app::validateCommitNodeText({CommitTargetKind::File, path, {}, {}});
    app::validateFileCommitTarget(target);
    const auto letters = systemVolumeRepository()->mountedLetters(compat::volumePath(target.volumeId));
    return letters.empty() ? std::string{} : letters.front();
  }

  app::FileCommitTarget resolveFileTarget(const QString& path) const override {
    app::validateCommitNodeText({CommitTargetKind::File, path, {}, {}});
    const auto absolute = winfs::extendedPath(path.toStdWString()).native();
    // UWF addresses the volume named by the input root. Resolving the full
    // descendant would substitute another volume when it crosses a mount point.
    const auto rootLength = volumeRootLength(absolute);
    auto root = absolute.substr(0, rootLength);
    if (root.back() != L'\\') root += L'\\';
    std::array<wchar_t, MAX_PATH + 1> volume{};
    if (!GetVolumeNameForVolumeMountPointW(root.c_str(), volume.data(), static_cast<DWORD>(volume.size())))
      throw WindowsSystemError(GetLastError(), "resolve file volume identity");
    const auto id = compat::parseVolumeId(wideToUtf8(volume.data()));
    if (!id) throw WindowsSystemError(ERROR_INVALID_DATA, "resolve mounted volume GUID");
    auto tail = std::wstring_view(absolute).substr(rootLength);
    while (!tail.empty() && tail.front() == L'\\') tail.remove_prefix(1);
    return {*id, u'\\' + QString::fromWCharArray(tail.data(), static_cast<qsizetype>(tail.size()))};
  }

  bool exists(const CommitNode& target) const override {
    app::validateCommitNodeText(target);
    if (target.kind == CommitTargetKind::RegistryKey || target.kind == CommitTargetKind::RegistryValue) {
      const auto key = target.path.toStdString();
      const auto status =
          target.kind == CommitTargetKind::RegistryKey ? regkey::probeKeyNoLinks(key) : regkey::probeValueNoLinks(key, target.valueName.toStdString());
      if (status == regkey::ProbeStatus::SymbolicLink) throw WindowsSystemError(ERROR_CANT_RESOLVE_FILENAME, "inspect registry symbolic link");
      return status == regkey::ProbeStatus::Present;
    }
    const auto bound = app::bindFileCommitTarget(*this, target);
    const auto boundPath = executionPath(bound);
    const auto type = inspectWithinVolume(boundPath);
    if (type == winfs::EntryType::NameSurrogate) throw WindowsSystemError(ERROR_CANT_RESOLVE_FILENAME, "verify an exact file target across a reparse point");
    if (type == winfs::EntryType::Missing) return false;
    const auto sameVolume = belongsToVolume(boundPath, bound.fileTarget->volumeId);
    if (!sameVolume) return false;
    if (!*sameVolume) throw WindowsSystemError(ERROR_CANT_RESOLVE_FILENAME, "verify an exact file target across a reparse point");
    return true;
  }

  std::optional<CommitNode> inspect(const CommitNode& target) const override {
    app::validateCommitNodeText(target);
    if (target.kind == CommitTargetKind::RegistryKey || target.kind == CommitTargetKind::RegistryValue) {
      const auto key = target.path.toStdString();
      const auto status =
          target.kind == CommitTargetKind::RegistryKey ? regkey::probeKeyNoLinks(key) : regkey::probeValueNoLinks(key, target.valueName.toStdString());
      if (status == regkey::ProbeStatus::SymbolicLink) {
        auto skipped = target;
        skipped.skip = {app::CommitSkipReason::ReparsePoint, {}};
        return skipped;
      }
      if (status == regkey::ProbeStatus::Missing) return std::nullopt;
      return target;
    }

    auto node = target;
    if (node.fileTarget)
      app::validateFileCommitTarget(*node.fileTarget);
    else
      node = app::bindFileCommitTarget(*this, std::move(node));
    const auto boundPath = executionPath(node);
    const auto type = inspectWithinVolume(boundPath);
    if (type == winfs::EntryType::Missing) return std::nullopt;
    if (type == winfs::EntryType::Directory) node.kind = CommitTargetKind::Folder;
    if (type == winfs::EntryType::File) node.kind = CommitTargetKind::File;
    if (type == winfs::EntryType::NameSurrogate) {
      node.skip = {app::CommitSkipReason::ReparsePoint, {}};
    } else {
      const auto sameVolume = belongsToVolume(boundPath, node.fileTarget->volumeId);
      if (!sameVolume) return std::nullopt;
      if (!*sameVolume) node.skip = {app::CommitSkipReason::ReparsePoint, {}};
    }
    return node;
  }

  QString enumerateChildren(const CommitNode& target, const std::stop_token stop, const CommitNodeVisitor& discover) const override {
    app::validateCommitNodeText(target);
    if (target.kind == CommitTargetKind::Folder) {
      try {
        const auto observedTarget = inspect(target);
        if (!observedTarget) throw WindowsSystemError(ERROR_PATH_NOT_FOUND, "enumerate selected directory");
        if (observedTarget->skip) throw WindowsSystemError(ERROR_CANT_RESOLVE_FILENAME, "enumerate selected directory across a reparse point");
        if (observedTarget->kind != CommitTargetKind::Folder) throw WindowsSystemError(ERROR_DIRECTORY, "enumerate selected directory");
        const auto& bound = *observedTarget;
        winfs::enumerate(executionPath(bound), stop, [&](const auto& path, const auto& observed) {
          const auto name = QString::fromStdWString(path.filename().native());
          auto relative = bound.fileTarget->relativePath;
          if (!relative.endsWith(u'\\')) relative += u'\\';
          relative += name;
          CommitNode child{observed.directory ? CommitTargetKind::Folder : CommitTargetKind::File,
                           QString::fromStdWString((std::filesystem::path(bound.path.toStdWString()) / path.filename()).wstring()),
                           {},
                           observed.nameSurrogate ? app::CommitSkip{app::CommitSkipReason::ReparsePoint, {}} : app::CommitSkip{},
                           app::FileCommitTarget{bound.fileTarget->volumeId, relative}};
          discover(child);
        });
      } catch (const std::system_error& error) {
        return QString::fromUtf8(error.what());
      }
      return {};
    }
    if (target.kind != CommitTargetKind::RegistryKey) return {};
    const auto key = target.path.toStdString();
    const QString childPrefix = target.path.endsWith(u'\\') ? target.path : target.path + u'\\';
    try {
      // Single open with REG_OPTION_OPEN_LINK validates non-link status and enumerates both values and subkeys.
      regkey::visitValuesAndSubkeys(
          key, [&](const std::string& name) { discover({CommitTargetKind::RegistryValue, target.path, QString::fromStdString(name), {}}); },
          [&](const std::string& name) { discover({CommitTargetKind::RegistryKey, childPrefix + QString::fromStdString(name), {}, {}}); }, stop);
    } catch (const std::exception& error) {
      return QString::fromUtf8(error.what());
    }
    return {};
  }
};
}  // namespace

std::shared_ptr<const app::CommitTraversalSource> systemCommitTraversalSource() {
  static const auto source = std::make_shared<SystemCommitTraversalSource>();
  return source;
}
}  // namespace uwf::windows
