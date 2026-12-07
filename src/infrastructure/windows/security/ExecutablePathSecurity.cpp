// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/security/ExecutablePathSecurity.h"

// clang-format off
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
// clang-format on

#include <filesystem>
#include <stdexcept>
#include <vector>

#include "foundation/text/StringUtil.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/filesystem/WindowsFileSystem.h"
#include "infrastructure/windows/resources/UniqueHandle.h"

namespace uwf::windows {
namespace {

constexpr wchar_t kTrustedInstallerSidString[] = L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464";

constexpr DWORD kObjectWriteMask = DELETE | WRITE_DAC | WRITE_OWNER | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES | GENERIC_WRITE | GENERIC_ALL;
constexpr DWORD kFileWriteMask = kObjectWriteMask | FILE_WRITE_DATA | FILE_APPEND_DATA;
constexpr DWORD kDirectoryReplacementMask = kObjectWriteMask | FILE_DELETE_CHILD;
constexpr DWORD kInstallDirectoryWriteMask = kDirectoryReplacementMask | FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY;

bool isServicePathAdministrator(PSID sid, PSID trustedInstaller) {
  return sid && IsValidSid(sid) &&
         (IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid) || EqualSid(sid, trustedInstaller));
}

void verifyObjectSecurity(const std::filesystem::path& path, const bool isDirectory, const DWORD forbiddenMask, PSID trustedInstaller) {
  const auto extended = winfs::extendedPath(path);
  const DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | (isDirectory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL);
  const UniqueHandle handle(CreateFileW(extended.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                        OPEN_EXISTING, flags, nullptr));
  if (!handle.valid()) throwLastWindowsError("open service path object for security inspection");

  FILE_ATTRIBUTE_TAG_INFO fileInfo{};
  if (!GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &fileInfo, sizeof(fileInfo))) {
    throwLastWindowsError("query service path object attributes");
  }
  if ((fileInfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && (isDirectory || fileInfo.ReparseTag != IO_REPARSE_TAG_WOF)) {
    throw std::runtime_error("enhanced mode service path contains an untrusted reparse point");
  }
  const bool observedDirectory = (fileInfo.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  if (observedDirectory != isDirectory) {
    throw std::runtime_error("enhanced mode service path object type changed unexpectedly");
  }

  if (!isDirectory) {
    DWORD fsFlags = 0;
    if (!GetVolumeInformationByHandleW(handle.get(), nullptr, 0, nullptr, nullptr, &fsFlags, nullptr, 0)) {
      throwLastWindowsError("query service executable volume capabilities");
    }
    if ((fsFlags & FILE_PERSISTENT_ACLS) == 0) {
      throw std::runtime_error("enhanced mode service executable must reside on a local volume with persistent ACLs");
    }
  }

  PSID ownerSid = nullptr;
  PACL dacl = nullptr;
  LocalMemory<void> descriptor;
  const DWORD secResult = GetSecurityInfo(handle.get(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &ownerSid, nullptr, &dacl,
                                          nullptr, descriptor.put());
  if (secResult != ERROR_SUCCESS) {
    throw WindowsSystemError(secResult, "read security descriptor for service executable path");
  }

  if (!isServicePathAdministrator(ownerSid, trustedInstaller)) {
    throw std::runtime_error("enhanced mode service executable and all parent directories must be owned by SYSTEM, Administrators, or TrustedInstaller");
  }
  if (!dacl) {
    throw std::runtime_error("enhanced mode service executable path has a NULL DACL and is writable by non-administrators");
  }

  ACL_SIZE_INFORMATION aclInfo{};
  if (!GetAclInformation(dacl, &aclInfo, static_cast<DWORD>(sizeof(aclInfo)), AclSizeInformation)) {
    throwLastWindowsError("inspect DACL for service executable path");
  }

  for (DWORD index = 0; index < aclInfo.AceCount; ++index) {
    LPVOID rawAce = nullptr;
    if (!GetAce(dacl, index, &rawAce) || !rawAce) {
      throwLastWindowsError("read ACE for service executable path");
    }
    const auto* header = static_cast<const ACE_HEADER*>(rawAce);
    if ((header->AceFlags & INHERIT_ONLY_ACE) != 0) continue;

    switch (header->AceType) {
      case ACCESS_DENIED_ACE_TYPE:
      case ACCESS_DENIED_OBJECT_ACE_TYPE:
      case ACCESS_DENIED_CALLBACK_ACE_TYPE:
      case ACCESS_DENIED_CALLBACK_OBJECT_ACE_TYPE:
        continue;
      case ACCESS_ALLOWED_ACE_TYPE:
      case ACCESS_ALLOWED_CALLBACK_ACE_TYPE: {
        const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(rawAce);
        const PSID sid = static_cast<PSID>(const_cast<DWORD*>(&ace->SidStart));
        if (isServicePathAdministrator(sid, trustedInstaller)) continue;

        if ((ace->Mask & forbiddenMask) != 0) {
          throw std::runtime_error(
              "enhanced mode service executable must reside in an administrator-protected directory (non-administrator write permission detected)");
        }
        break;
      }
      default:
        throw std::runtime_error("enhanced mode service executable path contains an unsupported access-control entry");
    }
  }
}

}  // namespace

std::wstring validateServiceExecutablePathSecurity(const std::wstring_view executablePath) {
  if (executablePath.empty()) throw std::invalid_argument("enhanced mode service executable path cannot be empty");
  if (executablePath.find(L'"') != std::wstring_view::npos || executablePath.find(L'\0') != std::wstring_view::npos) {
    throw std::runtime_error("enhanced mode service executable path contains invalid characters");
  }

  const std::filesystem::path rawCandidate = std::filesystem::path(executablePath).lexically_normal();
  if (!rawCandidate.is_absolute()) {
    throw std::runtime_error("enhanced mode service executable path must be absolute");
  }

  // Canonicalize the executable path through its opened handle before inspecting
  // volume type and every parent directory ACL. Reject any intermediate junction,
  // directory symlink, SUBST drive, or 8.3 alias by requiring the normalized
  // input path to match the kernel-resolved canonical path.
  std::filesystem::path candidate;
  {
    const auto extendedRaw = winfs::extendedPath(rawCandidate);
    const UniqueHandle file(CreateFileW(extendedRaw.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file.valid()) throwLastWindowsError("open service executable for canonical path resolution");
    const DWORD needed = GetFinalPathNameByHandleW(file.get(), nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (needed == 0) throwLastWindowsError("measure canonical service executable path");
    std::wstring canonical(needed, L'\0');
    const DWORD written = GetFinalPathNameByHandleW(file.get(), canonical.data(), needed, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (written == 0 || written >= needed) throwLastWindowsError("resolve canonical service executable path");
    canonical.resize(written);
    if (canonical.starts_with(LR"(\\?\UNC\)")) {
      throw std::runtime_error("enhanced mode service executable must reside on a local fixed drive");
    }
    if (canonical.starts_with(LR"(\\?\)")) canonical.erase(0, 4);
    if (canonical.size() < 3 || !isAsciiLetter(canonical[0]) || canonical[1] != L':' || canonical[2] != L'\\') {
      throw std::runtime_error("enhanced mode service executable must reside on a mounted local drive");
    }
    candidate = std::filesystem::path(std::move(canonical)).lexically_normal();

    std::wstring rawNormalized = rawCandidate.native();
    if (rawNormalized.starts_with(LR"(\\?\)")) rawNormalized.erase(0, 4);
    if (CompareStringOrdinal(rawNormalized.c_str(), static_cast<int>(rawNormalized.size()), candidate.native().c_str(),
                             static_cast<int>(candidate.native().size()), TRUE) != CSTR_EQUAL) {
      throw std::runtime_error("enhanced mode service executable path must not traverse symbolic links, junctions, or substituted drives");
    }
  }

  const auto extendedCandidate = winfs::extendedPath(candidate);
  std::vector<wchar_t> volumeRoot(extendedCandidate.native().size() + 2, L'\0');
  if (!GetVolumePathNameW(extendedCandidate.c_str(), volumeRoot.data(), static_cast<DWORD>(volumeRoot.size()))) {
    throwLastWindowsError("resolve volume root for service executable path");
  }
  if (GetDriveTypeW(volumeRoot.data()) != DRIVE_FIXED) {
    throw std::runtime_error("enhanced mode service executable must reside on a local fixed drive");
  }

  LocalMemory<void> trustedInstaller;
  if (!ConvertStringSidToSidW(kTrustedInstallerSidString, trustedInstaller.put())) throwLastWindowsError("resolve TrustedInstaller SID");
  verifyObjectSecurity(candidate, false, kFileWriteMask, trustedInstaller.get());

  const std::filesystem::path root = candidate.root_path();
  std::filesystem::path current = candidate.parent_path();
  if (current.empty()) {
    throw std::runtime_error("enhanced mode service executable has no parent directory");
  }
  for (;;) {
    const bool isRoot = current == root;
    // Creating siblings in a higher ancestor cannot replace an existing protected
    // component. The executable's directory must also exclude new adjacent DLLs.
    const DWORD mask = current == candidate.parent_path() ? kInstallDirectoryWriteMask : kDirectoryReplacementMask;
    verifyObjectSecurity(current, true, mask, trustedInstaller.get());
    if (isRoot) break;
    const std::filesystem::path next = current.parent_path();
    if (next.empty() || next == current) break;
    current = next;
  }
  return candidate.native();
}

}  // namespace uwf::windows
