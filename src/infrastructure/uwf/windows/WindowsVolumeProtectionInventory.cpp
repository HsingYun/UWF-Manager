// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/uwf/windows/WindowsVolumeProtectionInventory.h"

#include <Windows.h>
#include <objbase.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>

#include "infrastructure/uwf/errors/WindowsUwfError.h"
#include "infrastructure/uwf/windows/RuntimeAdmissionFacts.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows {
namespace {
void throwIfCanceled(const compat::Context& context) {
  if (context.stop.stop_requested()) throw compat::Error({compat::ErrorKind::Canceled, compat::Effect::None, "Volume scope observation canceled", {}});
}
[[noreturn]] void failWindows(const DWORD error, const char* operation) {
  const auto detail = windowsErrorMessage(error);
  throw compat::Error({classifyWindowsUwfError(error, WindowsUwfErrorContext::Observation).value_or(compat::ErrorKind::Failed),
                       compat::Effect::None,
                       detail,
                       {{"WindowsVolumeScope", operation, static_cast<std::int64_t>(HRESULT_FROM_WIN32(error)), detail}}});
}
[[noreturn]] void malformed(const char* detail) { throw compat::Error({compat::ErrorKind::Protocol, compat::Effect::None, detail, {}}); }
std::optional<std::string> systemPartition() {
  // Native VolumeAddAll queries the boot partition independently of the Windows
  // volume identity using IOCTL_MOUNTDEV_QUERY_STABLE_GUID (0x4d0018).
  UniqueHandle partition(CreateFileW(L"\\\\?\\SystemPartition", FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!partition.valid()) {
    const auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return std::nullopt;
    failWindows(error, "open system partition");
  }
  GUID identity{};
  DWORD returned = 0;
  if (!DeviceIoControl(partition.get(), 0x4d0018, nullptr, 0, &identity, sizeof(identity), &returned, nullptr))
    failWindows(GetLastError(), "read system partition stable GUID");
  if (returned != sizeof(identity)) malformed("The system partition stable GUID response is incomplete");
  std::array<wchar_t, 39> text{};
  if (StringFromGUID2(identity, text.data(), static_cast<int>(text.size())) != static_cast<int>(text.size()))
    malformed("The system partition stable GUID could not be formatted");
  const auto volume = compat::parseVolumeId(wideToUtf8(text.data()));
  if (!volume || *volume == "00000000-0000-0000-0000-000000000000") malformed("The system partition stable GUID is invalid");
  return *volume;
}
}  // namespace
compat::VolumeProtectionInventory readVolumeProtectionInventory(const bool currentFilter, const compat::Context& context) {
  throwIfCanceled(context);
  compat::VolumeProtectionInventory result;
  std::array<wchar_t, MAX_PATH + 50> name{};
  const UniqueVolumeFindHandle enumeration(FindFirstVolumeW(name.data(), static_cast<DWORD>(name.size())));
  if (!enumeration.valid()) failWindows(GetLastError(), "enumerate physical volumes for protection");
  std::optional<std::string> partition;
  try {
    partition = systemPartition();
  } catch (const compat::Error& error) {
    if (error.failure().kind == compat::ErrorKind::Canceled) throw;
    // VolumeAddAll uses this alias as an optional extra identity. A failed
    // lookup does not invalidate identities returned by FindFirst/NextVolume.
    result.warnings.push_back(std::string("System partition: ") + error.what());
  }
  std::vector<std::string> hormUnprotected;
  bool hormComplete = currentFilter;
  const auto observe = [&](const std::string& id, bool systemMember, bool trackHorm) {
    auto observed = inspectVolumeAdmissionWithHorm(id, currentFilter, context);
    if (trackHorm && hormComplete) {
      if (!observed.hormProtected)
        hormComplete = false;
      else if (!*observed.hormProtected)
        hormUnprotected.push_back(id);
    }
    result.recordAdmission(id, std::move(observed.admission), systemMember);
  };
  try {
    do {
      throwIfCanceled(context);
      const auto identity = compat::parseVolumeId(wideToUtf8(name.data()));
      if (!identity) malformed("Physical volume enumeration returned an invalid identity");
      const bool systemMember = partition == identity;
      observe(*identity, systemMember, true);
      if (systemMember) partition.reset();
    } while (FindNextVolumeW(enumeration.get(), name.data(), static_cast<DWORD>(name.size())));
    const auto error = GetLastError();
    if (error != ERROR_NO_MORE_FILES) failWindows(error, "enumerate physical volumes for protection");
    if (partition) observe(*partition, true, false);
    if (auto* scope = std::get_if<std::vector<std::string>>(&result.scope)) std::ranges::sort(*scope);
    if (hormComplete) result.hormUnprotectedVolumes = std::move(hormUnprotected);
  } catch (const compat::Error& error) {
    if (error.failure().kind == compat::ErrorKind::Canceled) throw;
    result.scope = error.failure();
  }
  return result;
}
}  // namespace uwf::windows
