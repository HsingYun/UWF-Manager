// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/uwf/windows/RuntimeAdmissionFacts.h"

#include <Windows.h>

#include <array>
#include <cstddef>
#include <exception>
#include <memory>
#include <new>
#include <string_view>
#include <type_traits>
#include <vector>

#include "infrastructure/uwf/windows/PhysicalVolumeObservation.h"
#include "infrastructure/uwf/windows/VolumeDeviceIo.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/registry/RegistryKey.h"
#include "infrastructure/windows/resources/UniqueHandle.h"
#include "infrastructure/windows/security/TokenSecurity.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows {
namespace {
using namespace compat;
constexpr DWORD kRomDispositionIoctl = 0x2249c4;
constexpr DWORD kVolumeStateIoctl = 0x22496c;
constexpr std::string_view kFactSource = "WindowsRuntimeAdmission";
constexpr char kCancelMessage[] = "The UWF admission observation was canceled";
namespace volumeState {
// Driver volume admission states used by protection eligibility checks.
constexpr DWORD protectedVolume = 2;
constexpr DWORD ineligibleForProtection = 3;
}  // namespace volumeState
// Fixed 16-byte volume admission output returned by the volume-state query.
// Unused fields remain opaque.
struct UwfVolumeAdmissionState {
  DWORD state;
  std::array<DWORD, 2> opaque;
  BYTE mounted;  // Nonzero when the volume is currently mounted.
  std::array<BYTE, 3> reserved;
};
static_assert(sizeof(UwfVolumeAdmissionState) == 16 && offsetof(UwfVolumeAdmissionState, mounted) == 12);

void throwIfCanceled(const Context& context) { checkDeviceObservationCanceled(context.stop, kCancelMessage); }
[[noreturn]] void failWindows(const DWORD error, const char* const operation) { failDeviceWindowsError(kFactSource, error, operation); }
[[noreturn]] void protocol(const char* const operation, const char* const detail) { failDeviceProtocolError(kFactSource, operation, detail); }
UniqueHandle openVolume(const std::wstring& path, const Context& context) {
  return openReadOnlyDevice(path, kFactSource, "open admission device", context.stop, kCancelMessage);
}
DWORD readDevice(HANDLE device, const DWORD code, void* const output, const DWORD outputBytes, const char* const operation, const Context& context) {
  return queryDeviceIoctl(device, code, nullptr, 0, output, outputBytes, outputBytes, kFactSource, operation, context.stop, kCancelMessage, false);
}
DWORD readVolumeState(HANDLE device, UwfVolumeAdmissionState& state, const Context& context) {
  return readDevice(device, kVolumeStateIoctl, &state, sizeof(state), "read UWF volume admission state", context);
}
VolumeAdmissionWithHorm inspect(const std::string& volume, const bool currentFilter, const Context& context) {
  UniqueHandle device;
  const auto facts = readPhysicalVolumeFacts(volume, context.stop, currentFilter ? &device : nullptr);
  switch (core::physicalVolumeAdmission(facts)) {
    case core::PhysicalVolumeAdmission::NotFixedMedia:
      return {VolumeAdmission{false, false}, currentFilter ? std::optional{true} : std::nullopt};
    case core::PhysicalVolumeAdmission::UnsupportedBus:
      return {VolumeAdmission{true, false}, currentFilter ? std::optional{true} : std::nullopt};
    case core::PhysicalVolumeAdmission::Unknown:
      throw Error({ErrorKind::Unavailable, Effect::None, "The physical volume admission could not be determined", {}});
    case core::PhysicalVolumeAdmission::Eligible:
      break;
  }
  if (currentFilter) {
    if (!device.valid()) device = openVolume(volumeDeviceObjectPath(volume, "The UWF volume identity must be a complete GUID"), context);
    // The volume-state query returns both volume admission state and mounted
    // flag in one call. Ineligible volumes (state == 3) and unmounted volumes
    // do not block HORM; otherwise protected state (state == 2) is required.
    UwfVolumeAdmissionState state{};
    const DWORD error = readVolumeState(device.get(), state, context);
    if (error != ERROR_SUCCESS) failWindows(error, "read UWF volume admission state");
    if (state.state == volumeState::ineligibleForProtection) return {VolumeAdmission{true, false}, true};
    return {VolumeAdmission{true, true}, state.mounted == 0 || state.state == volumeState::protectedVolume};
  }
  return {VolumeAdmission{true, true}, std::nullopt};
}
bool hormVolumeProtected(const std::string& identity, const Context& context) { return inspect(identity, true, context).hormProtected.value_or(false); }
template <class Function, class OnFailure>
auto observeWith(Function&& function, OnFailure&& onFailure) {
  try {
    return function();
  } catch (const Error& error) {
    return onFailure(error.failure());
  } catch (const std::bad_alloc& error) {
    return onFailure(Failure{ErrorKind::ResourceExhausted, Effect::None, error.what(), {}});
  } catch (const std::exception& error) {
    return onFailure(Failure{ErrorKind::Failed, Effect::None, error.what(), {}});
  }
}
template <class Function>
Response observe(Function&& function) {
  return observeWith([&] { return Response::success(function()); },
                     [](const Failure& failure) { return Response::fail(failure.kind, failure.message, Effect::None, failure.diagnostics); });
}
template <class Result, class Function>
Result observeVariant(Function&& function) {
  return observeWith([&]() -> Result { return function(); }, [](Failure failure) -> Result { return failure; });
}
// The shared walk preserves the boolean query's first-blocker exit. Only the
// detail observation collects all blocked identities and continues enumeration.
HormVolumeProtectionDetailsResult observeHormProtection(const Context& context, const bool collectBlockers) {
  return observeVariant<HormVolumeProtectionDetailsResult>([&] {
    throwIfCanceled(context);
    HormVolumeProtectionDetails result;
    std::array<wchar_t, MAX_PATH + 50> name{};
    const UniqueVolumeFindHandle enumeration(FindFirstVolumeW(name.data(), static_cast<DWORD>(name.size())));
    if (!enumeration.valid()) failWindows(GetLastError(), "enumerate HORM admission volumes");
    do {
      const auto identity = parseVolumeId(wideToUtf8(name.data()));
      if (!identity) protocol("enumerate HORM admission volumes", "Windows returned an invalid volume identity");
      if (!hormVolumeProtected(*identity, context)) {
        result.allProtected = false;
        if (!collectBlockers) return result;
        result.unprotectedVolumes.push_back(*identity);
      }
      throwIfCanceled(context);
    } while (FindNextVolumeW(enumeration.get(), name.data(), static_cast<DWORD>(name.size())));
    const auto error = GetLastError();
    if (error != ERROR_NO_MORE_FILES) failWindows(error, "enumerate HORM admission volumes");
    return result;
  });
}
std::optional<DWORD> servicingDword(const std::string_view key, const std::string_view name, const compat::Context& context) {
  throwIfCanceled(context);
  try {
    const auto value = regkey::readDword(key, name);
    throwIfCanceled(context);
    return value;
  } catch (const WindowsSystemError& error) {
    const auto code = static_cast<DWORD>(error.code().value());
    if (code == ERROR_DATATYPE_MISMATCH || code == ERROR_INVALID_DATA || code == ERROR_MORE_DATA)
      protocol("read servicing admission state", "The servicing value is not a four-byte REG_DWORD");
    failWindows(code, "read servicing admission state");
  }
}
}  // namespace

compat::Response readRomDisposition(const compat::Context& context) {
  return observe([&] {
    auto device = openVolume(L"\\\\.\\UwfvolControl", context);
    DWORD disposition = 0;
    const DWORD error = readDevice(device.get(), kRomDispositionIoctl, &disposition, sizeof(disposition), "read ROM disposition", context);
    if (error != ERROR_SUCCESS) failWindows(error, "read ROM disposition");
    return static_cast<std::uint32_t>(disposition);
  });
}
VolumeAdmissionWithHorm inspectVolumeAdmissionWithHorm(const std::string& volume, const bool currentFilter, const compat::Context& context) {
  return observeWith([&] { return inspect(volume, currentFilter, context); },
                     [](Failure failure) -> VolumeAdmissionWithHorm { return {std::move(failure), std::nullopt}; });
}
compat::VolumeAdmissionResult inspectVolumeAdmission(const std::string& volume, const bool currentFilter, const compat::Context& context) {
  return inspectVolumeAdmissionWithHorm(volume, currentFilter, context).admission;
}
compat::Response readHormVolumeProtection(const compat::Context& context) {
  const auto observed = observeHormProtection(context, false);
  if (const auto* failure = std::get_if<compat::Failure>(&observed))
    return compat::Response::fail(failure->kind, failure->message, compat::Effect::None, failure->diagnostics);
  return compat::Response::success(std::get<HormVolumeProtectionDetails>(observed).allProtected);
}
HormVolumeProtectionDetailsResult readHormVolumeProtectionDetails(const compat::Context& context) { return observeHormProtection(context, true); }
compat::Response readCapturedSettingsAvailable(const compat::Context& context) {
  return observe([&] {
    throwIfCanceled(context);
    try {
      const auto value = regkey::readDword(R"(HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\UWFVOL\Parameters.Default)", "CapturedUwfSettings");
      throwIfCanceled(context);
      return value == 1u;
    } catch (const WindowsSystemError& error) {
      const auto code = static_cast<DWORD>(error.code().value());
      if (code == ERROR_DATATYPE_MISMATCH || code == ERROR_INVALID_DATA || code == ERROR_MORE_DATA) return false;
      failWindows(code, "read captured UWF settings");
    }
  });
}
compat::Response readShutdownPrivilegeAvailable(const compat::Context& context) {
  return observe([&] {
    throwIfCanceled(context);
    try {
      // Native power enables the privilege itself; possession suffices here.
      // This client-token observation does not describe a WMI host's token.
      const bool available = hasCurrentProcessPrivilege(SE_SHUTDOWN_NAME);
      throwIfCanceled(context);
      return available;
    } catch (const WindowsSystemError& error) {
      const auto code = static_cast<DWORD>(error.code().value());
      if (code == ERROR_INVALID_DATA) protocol("read process shutdown privileges", error.what());
      failWindows(code, "read process shutdown privileges");
    }
  });
}
compat::ServicingAdmissionResult readServicingAdmission(const compat::Context& context) {
  return observeVariant<compat::ServicingAdmissionResult>([&] {
    constexpr std::string_view statePath = R"(HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\UwfServicingSvc\Servicing)";
    constexpr std::string_view runtimePath = R"(HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\UwfServicingSvc\Servicing\Runtime)";
    // Default missing Status values to not-started without creating the registry key.
    compat::ServicingAdmissionFacts facts{servicingDword(statePath, "Status", context).value_or(compat::servicingStatus::notStarted), std::nullopt};
    // The transition validates Information before branching on Status, even for a no-op.
    (void)servicingDword(statePath, "Information", context);
    if (facts.status == compat::servicingStatus::started || facts.status == compat::servicingStatus::failed) {
      if (const auto saved = servicingDword(runtimePath, "FilterState", context)) facts.savedFilter = *saved == 1;
    }
    return facts;
  });
}
}  // namespace uwf::windows
