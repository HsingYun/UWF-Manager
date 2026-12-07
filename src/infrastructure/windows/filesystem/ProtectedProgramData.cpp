// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
// MinGW's sddl.h and shlobj.h require Win32 declarations first.
// clang-format off
#include <windows.h>
#include <accctrl.h>
#include <aclapi.h>
#include <knownfolders.h>
#include <objbase.h>
#include <sddl.h>
#include <shlobj.h>
// clang-format on

#include "infrastructure/windows/filesystem/ProtectedProgramData.h"

#include "infrastructure/windows/resources/UniqueHandle.h"

namespace uwf::windows {
namespace {

bool hasProtectedAdminOnlyDacl(const PSECURITY_DESCRIPTOR descriptor, const PACL dacl) noexcept {
  if (!descriptor || !dacl) return false;
  SECURITY_DESCRIPTOR_CONTROL control = 0;
  DWORD revision = 0;
  if (!GetSecurityDescriptorControl(descriptor, &control, &revision)) return false;
  if ((control & SE_DACL_PRESENT) == 0 || (control & SE_DACL_PROTECTED) == 0) return false;

  ACL_SIZE_INFORMATION sizeInfo{};
  if (!GetAclInformation(dacl, &sizeInfo, sizeof(sizeInfo), AclSizeInformation) || sizeInfo.AceCount == 0) return false;

  bool systemDirectFull = false;
  bool adminDirectFull = false;
  bool systemInheritsFull = false;
  bool adminInheritsFull = false;
  constexpr BYTE kBothInherit = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;

  for (DWORD index = 0; index < sizeInfo.AceCount; ++index) {
    void* rawAce = nullptr;
    if (!GetAce(dacl, index, &rawAce) || !rawAce) return false;
    const auto* header = static_cast<const ACE_HEADER*>(rawAce);
    if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
    const auto* allowed = static_cast<const ACCESS_ALLOWED_ACE*>(rawAce);
    const PSID sid = const_cast<PSID>(reinterpret_cast<const void*>(&allowed->SidStart));
    const bool isSystem = IsWellKnownSid(sid, WinLocalSystemSid) != FALSE;
    const bool isAdmin = IsWellKnownSid(sid, WinBuiltinAdministratorsSid) != FALSE;
    if (!isSystem && !isAdmin) return false;

    const bool fullMask = allowed->Mask == GENERIC_ALL || (allowed->Mask & FILE_ALL_ACCESS) == FILE_ALL_ACCESS;
    if (!fullMask) continue;
    const bool direct = (header->AceFlags & INHERIT_ONLY_ACE) == 0;
    const bool inherits = (header->AceFlags & kBothInherit) == kBothInherit;
    if (isSystem) {
      if (direct) systemDirectFull = true;
      if (inherits) systemInheritsFull = true;
    } else {
      if (direct) adminDirectFull = true;
      if (inherits) adminInheritsFull = true;
    }
  }
  return systemDirectFull && adminDirectFull && systemInheritsFull && adminInheritsFull;
}

bool isOwnedByAdminOrSystem(const PSID ownerSid) noexcept {
  return ownerSid && (IsWellKnownSid(ownerSid, WinLocalSystemSid) || IsWellKnownSid(ownerSid, WinBuiltinAdministratorsSid));
}

bool isSafeNonReparseDirectoryHandle(const HANDLE handle, BY_HANDLE_FILE_INFORMATION& info) noexcept {
  if (!GetFileInformationByHandle(handle, &info)) return false;
  return (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

}  // namespace

std::wstring protectedDiagnosticDirectoryAt(const std::wstring_view baseDirectory, const DiagnosticDirectory directory) noexcept {
  try {
    std::wstring base(baseDirectory);
    while (!base.empty() && (base.back() == L'\\' || base.back() == L'/')) base.pop_back();
    if (base.empty()) return {};

    LocalMemory<void> descriptor;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAD:P(A;OICI;GA;;;SY)(A;OICI;GA;;;BA)", SDDL_REVISION_1, descriptor.put(), nullptr)) {
      return {};
    }
    BOOL daclPresent = FALSE;
    BOOL daclDefaulted = FALSE;
    PACL expectedDacl = nullptr;
    if (!GetSecurityDescriptorDacl(descriptor.get(), &daclPresent, &expectedDacl, &daclDefaulted) || !daclPresent || !expectedDacl) {
      return {};
    }
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor.get(), FALSE};

    constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    constexpr DWORD kOpenFlags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;
    const auto ensureSecureDir = [&](const std::wstring& dir) -> bool {
      // Inspect existing directories read-only first so repeated launches neither
      // dirty the UWF overlay with redundant SetSecurityInfo writes nor require WRITE_DAC.
      UniqueHandle handle(CreateFileW(dir.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING, kOpenFlags, nullptr));
      if (!handle.valid()) {
        const DWORD openError = GetLastError();
        if (openError != ERROR_FILE_NOT_FOUND && openError != ERROR_PATH_NOT_FOUND) return false;
        const bool created = CreateDirectoryW(dir.c_str(), &security) != FALSE;
        if (!created && GetLastError() != ERROR_ALREADY_EXISTS) return false;
        handle.reset(CreateFileW(dir.c_str(), READ_CONTROL | FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING, kOpenFlags, nullptr));
        if (!handle.valid()) return false;
      }

      BY_HANDLE_FILE_INFORMATION info{};
      if (!isSafeNonReparseDirectoryHandle(handle.get(), info)) return false;

      PSID ownerSid = nullptr;
      PACL existingDacl = nullptr;
      LocalMemory<void> existingSd;
      if (GetSecurityInfo(handle.get(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &ownerSid, nullptr, &existingDacl, nullptr,
                          existingSd.put()) != ERROR_SUCCESS) {
        return false;
      }
      if (!isOwnedByAdminOrSystem(ownerSid)) return false;
      if (hasProtectedAdminOnlyDacl(existingSd.get(), existingDacl)) return true;

      // DACL drifted: reopen with WRITE_DAC, confirm handle identity and owner, and restore the protected DACL.
      const UniqueHandle writeHandle(
          CreateFileW(dir.c_str(), READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING, kOpenFlags, nullptr));
      if (!writeHandle.valid()) return false;
      BY_HANDLE_FILE_INFORMATION writeInfo{};
      if (!isSafeNonReparseDirectoryHandle(writeHandle.get(), writeInfo)) return false;
      if (writeInfo.dwVolumeSerialNumber != info.dwVolumeSerialNumber || writeInfo.nFileIndexHigh != info.nFileIndexHigh ||
          writeInfo.nFileIndexLow != info.nFileIndexLow) {
        return false;
      }
      PSID writeOwnerSid = nullptr;
      LocalMemory<void> writeSd;
      if (GetSecurityInfo(writeHandle.get(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &writeOwnerSid, nullptr, nullptr, nullptr, writeSd.put()) !=
          ERROR_SUCCESS) {
        return false;
      }
      if (!isOwnedByAdminOrSystem(writeOwnerSid)) return false;
      return SetSecurityInfo(writeHandle.get(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, expectedDacl,
                             nullptr) == ERROR_SUCCESS;
    };

    const std::wstring appDir = base + L"\\UWF Manager";
    if (!ensureSecureDir(appDir)) return {};
    const std::wstring targetDir = appDir + (directory == DiagnosticDirectory::CrashDumps ? L"\\CrashDumps" : L"\\Logs");
    if (!ensureSecureDir(targetDir)) return {};
    return targetDir;
  } catch (...) {
    return {};
  }
}

std::wstring protectedDiagnosticDirectory(const DiagnosticDirectory directory) noexcept {
  try {
    UniqueWin32Resource<&CoTaskMemFree, PWSTR> programData;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramData, KF_FLAG_CREATE, nullptr, programData.put())) || !programData) {
      return {};
    }
    return protectedDiagnosticDirectoryAt(programData.get(), directory);
  } catch (...) {
    return {};
  }
}

}  // namespace uwf::windows
