// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/uwf/windows/native/NativeUwfBackend.h"

// clang-format off
#include <Windows.h>
#include <OleAuto.h>
// clang-format on

#include <algorithm>
#include <array>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "foundation/paths/DriveLetter.h"
#include "infrastructure/uwf/errors/WindowsUwfError.h"
#include "infrastructure/uwf/windows/native/NativeUwfAbi.h"
#include "infrastructure/windows/errors/WindowsSystemError.h"
#include "infrastructure/windows/resources/SystemLibrary.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace uwf::windows::backends {
namespace {
using namespace compat;
using ExportMap = std::unordered_map<std::string_view, NativeUwfProcedure>;
constexpr std::string_view backendName = "Native";
constexpr std::string_view arrayFreeImport = "free";
constexpr std::string_view arrayDeleteImport = "??_V@YAXPEAX@Z";
static_assert(sizeof(HRESULT) == 4 && sizeof(ULONG) == 4 && sizeof(bool) == 1 && sizeof(wchar_t) == 2);

struct PropertyApi {
  std::string_view get;
  std::string_view set;
  bool sessionGetter;
};
constexpr std::array booleanApis{PropertyApi{"UwfCfgGetFilterEnabled", "UwfCfgSetFilterEnabled", true},
                                 PropertyApi{"UwfCfgGetShutdownPending", {}, false},
                                 PropertyApi{"UwfCfgGetHormEnabled", "UwfCfgSetHormEnabled", false},
                                 PropertyApi{"UwfCfgGetServicingModeEnabled", "UwfCfgSetServicingModeEnabled", true},
                                 PropertyApi{"UwfCfgGetPersistDomainSecretKey", "UwfCfgSetPersistDomainSecretKey", true},
                                 PropertyApi{"UwfCfgGetPersistTSCAL", "UwfCfgSetPersistTSCAL", true},
                                 PropertyApi{"UwfCfgGetOverlayCommitState", "UwfCfgSetOverlayCommitState", false},
                                 PropertyApi{{}, {}, false}};  // Shared read-only registry-persistence observation.
constexpr std::array numberApis{PropertyApi{"UwfCfgGetOverlayType", "UwfCfgSetOverlayType", true},
                                PropertyApi{"UwfCfgGetOverlayMaximumSize", "UwfCfgSetOverlayMaximumSize", true},
                                PropertyApi{"UwfCfgGetWarningThreshold", "UwfCfgSetWarningThreshold", false},
                                PropertyApi{"UwfCfgGetCriticalThreshold", "UwfCfgSetCriticalThreshold", false},
                                PropertyApi{"UwfCfgGetOverlayFlags", "UwfCfgSetOverlayFlags", true},
                                PropertyApi{"UwfCfgGetResetPersistentOverlay", "UwfCfgSetResetPersistentOverlay", false},
                                PropertyApi{"UwfCfgGetResetPersistentOverlaySavedMode", "UwfCfgSetResetPersistentOverlaySavedMode", true}};
static_assert(booleanApis.size() == static_cast<std::size_t>(BooleanProperty::Count));
static_assert(numberApis.size() == static_cast<std::size_t>(NumberProperty::Count));
constexpr std::array otherExports{"UwfCfgGetOverlayInformation",
                                  "UwfCfgGetVolumes",
                                  "UwfCfgGetDriveLetter",
                                  "UwfCfgGetVolumeProtected",
                                  "UwfCfgGetVolumeBindByDriveLetter",
                                  "UwfCfgAddVolume",
                                  "UwfCfgDoesVolumeExist",
                                  "UwfCfgRemoveVolume",
                                  "UwfCfgSetVolumeProtected",
                                  "UwfCfgSetVolumeBindByDriveLetter",
                                  "UwfCfgGetFileExclusions",
                                  "UwfCfgAddFileExclusion",
                                  "UwfCfgRemoveFileExclusion",
                                  "UwfCfgGetRegExclusions",
                                  "UwfCfgAddRegExclusion",
                                  "UwfCfgRemoveRegExclusion",
                                  "UwfCfgCommitFile",
                                  "UwfCfgCommitFileDeletion",
                                  "UwfCfgCommitRegistry",
                                  "UwfCfgCommitRegistryDeletion",
                                  "UwfCfgGetVolumeSwapfileSize",
                                  "UwfCfgSetVolumeSwapfileSize",
                                  "UwfCfgResetSettings",
                                  "UwfCfgShutdownSystem",
                                  "UwfCfgRestartSystem"};

template <class Property, std::size_t Count>
const PropertyApi& propertyApi(const Property property, const std::array<PropertyApi, Count>& apis) {
  return apis[static_cast<std::size_t>(property)];
}
std::string_view volumeSetter(const VolumeProperty property) {
  return property == VolumeProperty::Protected ? "UwfCfgSetVolumeProtected" : "UwfCfgSetVolumeBindByDriveLetter";
}
std::string_view powerExport(const PowerAction action) { return action == PowerAction::Shutdown ? "UwfCfgShutdownSystem" : "UwfCfgRestartSystem"; }
std::string_view exclusionExport(const ExclusionAction action, const bool registry) {
  if (registry) return action == ExclusionAction::Add ? "UwfCfgAddRegExclusion" : "UwfCfgRemoveRegExclusion";
  return action == ExclusionAction::Add ? "UwfCfgAddFileExclusion" : "UwfCfgRemoveFileExclusion";
}

struct Requirements {
  Requirements(std::initializer_list<std::string_view> symbols, const bool array = false, const bool drive = false, std::string reason = {})
      : exports(symbols), stringArray(array), driveLetter(drive), unsupported(std::move(reason)) {}
  std::vector<std::string_view> exports;
  bool stringArray = false;
  bool driveLetter = false;
  std::string unsupported;
};
Requirements requirements(const Request& request) {
  return std::visit(
      []<class T>(const T& item) -> Requirements {
        if constexpr (std::is_same_v<T, GetBoolean>) {
          const auto symbol = propertyApi(item.property, booleanApis).get;
          return symbol.empty() ? Requirements{{}, false, false, "The native API does not expose a getter for this property"} : Requirements{{symbol}};
        } else if constexpr (std::is_same_v<T, SetBoolean>) {
          if (item.property == BooleanProperty::ServicingEnabled)
            return {{}, false, false, "The native servicing flag does not implement the complete servicing transition"};
          const auto symbol = propertyApi(item.property, booleanApis).set;
          return symbol.empty() ? Requirements{{}, false, false, "The native API does not expose a setter for this property"} : Requirements{{symbol}};
        } else if constexpr (std::is_same_v<T, GetNumber>)
          return {{propertyApi(item.property, numberApis).get}};
        else if constexpr (std::is_same_v<T, SetNumber>)
          return {{propertyApi(item.property, numberApis).set}};
        else if constexpr (std::is_same_v<T, GetOverlayUsage>)
          return {{"UwfCfgGetOverlayInformation"}};
        else if constexpr (std::is_same_v<T, GetVolumes>)
          return {{"UwfCfgGetVolumes", "UwfCfgGetDriveLetter", "UwfCfgGetVolumeProtected", "UwfCfgGetVolumeBindByDriveLetter"}, true, true};
        else if constexpr (std::is_same_v<T, GetVolume>)
          return {{"UwfCfgDoesVolumeExist", "UwfCfgGetDriveLetter", "UwfCfgGetVolumeProtected", "UwfCfgGetVolumeBindByDriveLetter"}, false, true};
        else if constexpr (std::is_same_v<T, AddVolume>)
          return {{"UwfCfgAddVolume"}};
        else if constexpr (std::is_same_v<T, RemoveVolume>)
          return {{"UwfCfgRemoveVolume"}};
        else if constexpr (std::is_same_v<T, SetVolume>)
          return {{volumeSetter(item.property)}};
        else if constexpr (std::is_same_v<T, GetVolumeProperty>)
          return {{item.property == VolumeProperty::Protected ? "UwfCfgGetVolumeProtected" : "UwfCfgGetVolumeBindByDriveLetter"}};
        else if constexpr (std::is_same_v<T, SetOverlayOption> || isAllVolumeProtectionRequest<T>)
          return {{}, false, false, "This operation is composed by the UWF abstraction"};
        else if constexpr (std::is_same_v<T, GetFileExclusions>)
          return {{"UwfCfgGetFileExclusions"}, true};
        else if constexpr (std::is_same_v<T, EditFileExclusion>) {
          if (item.action == ExclusionAction::Clear) return {{}, false, false, "Exclusion clearing is composed by the shared configuration command"};
          return {{exclusionExport(item.action, false)}};
        } else if constexpr (std::is_same_v<T, FindFileExclusion>)
          return {{}, false, false, "File exclusion lookup is derived from this backend's scoped list"};
        else if constexpr (std::is_same_v<T, GetRegistryExclusions>)
          return {{"UwfCfgGetRegExclusions"}, true};
        else if constexpr (std::is_same_v<T, EditRegistryExclusion>) {
          if (item.action == ExclusionAction::Clear) return {{}, false, false, "Exclusion clearing is composed by the shared configuration command"};
          return {{exclusionExport(item.action, true)}};
        } else if constexpr (std::is_same_v<T, FindRegistryExclusion>)
          return {{}, false, false, "Registry exclusion lookup is derived from this backend's scoped list"};
        else if constexpr (std::is_same_v<T, CommitFile>)
          return {{"UwfCfgCommitFile"}};
        else if constexpr (std::is_same_v<T, CommitFileDeletion>)
          return {{"UwfCfgCommitFileDeletion"}};
        else if constexpr (std::is_same_v<T, CommitRegistry>)
          return {{"UwfCfgCommitRegistry"}};
        else if constexpr (std::is_same_v<T, CommitRegistryDeletion>)
          return {{"UwfCfgCommitRegistryDeletion"}};
        else if constexpr (std::is_same_v<T, GetOverlayFiles>)
          return {{}, false, false, "Overlay file enumeration has no verified named native C API"};
        else if constexpr (std::is_same_v<T, GetSwapfileSize>)
          return {{"UwfCfgGetVolumeSwapfileSize"}};
        else if constexpr (std::is_same_v<T, CreateSwapfile>)
          return {{"UwfCfgSetVolumeSwapfileSize"}};
        else if constexpr (std::is_same_v<T, ResetSettings>)
          return {{"UwfCfgResetSettings"}};
        else if constexpr (std::is_same_v<T, UpdateWindows>)
          return {{}, false, false, "Windows servicing updates have no verified named native C API"};
        else if constexpr (std::is_same_v<T, Power>)
          return {{powerExport(item.action)}};
      },
      request);
}

NativeUwfBindings systemBindings() {
  auto library = std::make_shared<SystemLibrary>(L"uwfcfgmgmt.dll");
  NativeUwfBindings bindings;
  if (!library->loaded()) {
    bindings.unavailableCode = static_cast<std::int64_t>(library->error());
    bindings.unavailableReason = windowsErrorMessage(library->error());
    return bindings;
  }
  bindings.resolveExport = [library](const std::string_view symbol) {
    return reinterpret_cast<NativeUwfProcedure>(library->resolve(std::string(symbol).c_str()));
  };
  bindings.resolveImport = [library](const std::string_view symbol) { return reinterpret_cast<NativeUwfProcedure>(library->importedSymbol(symbol)); };
  return bindings;
}

struct NativeFailure {
  ErrorKind kind;
  std::string operation;
  HRESULT code;
  std::string detail;
};

using ProducerDeallocate = native::Deallocate;
class StringArray final {
 public:
  explicit StringArray(const NativeUwfProcedure release) : m_release(reinterpret_cast<ProducerDeallocate>(release)) {}
  ~StringArray() {
    if (!m_array.items) return;
    const auto count = std::max<std::int32_t>(0, std::min(m_array.count, m_array.capacity));
    for (std::int32_t index = 0; index < count; ++index) SysFreeString(m_array.items[index]);
    m_release(m_array.items);
  }
  StringArray(const StringArray&) = delete;
  StringArray& operator=(const StringArray&) = delete;
  native::StringArray* output() { return &m_array; }
  std::vector<std::string> strings() const {
    if (m_array.count < 0 || m_array.capacity < m_array.count || (m_array.count != 0 && !m_array.items))
      throw NativeFailure{ErrorKind::Protocol, "ATL::CSimpleArray", E_UNEXPECTED, "The native string array violates the expected ABI"};
    std::vector<std::string> result;
    result.reserve(static_cast<std::size_t>(m_array.count));
    for (std::int32_t index = 0; index < m_array.count; ++index) {
      const auto value = m_array.items[index];
      result.push_back(wideToUtf8(std::wstring_view(value ? value : L"", value ? SysStringLen(value) : 0)));
    }
    return result;
  }

 private:
  native::StringArray m_array;
  ProducerDeallocate m_release;
};
class DriveLetterOutput final {
 public:
  explicit DriveLetterOutput(const NativeUwfProcedure release) : m_release(reinterpret_cast<ProducerDeallocate>(release)) {}
  ~DriveLetterOutput() {
    if (m_value) m_release(m_value);
  }
  DriveLetterOutput(const DriveLetterOutput&) = delete;
  DriveLetterOutput& operator=(const DriveLetterOutput&) = delete;
  wchar_t** output() { return &m_value; }
  std::string text() const {
    if (!m_value) throw NativeFailure{ErrorKind::Protocol, "UwfCfgGetDriveLetter", E_UNEXPECTED, "The native drive-letter getter returned no string"};
    auto result = wideToUtf8(m_value);
    if (!result.empty() && !drive::isDriveLetter(result))
      throw NativeFailure{ErrorKind::Protocol, "UwfCfgGetDriveLetter", E_UNEXPECTED, "The native drive-letter getter returned invalid drive metadata"};
    return result;
  }

 private:
  wchar_t* m_value = nullptr;
  ProducerDeallocate m_release;
};

class Calls final {
 public:
  Calls(const ExportMap& exports, const NativeUwfProcedure freeArray, const NativeUwfProcedure deleteArray, const Request& request, const Context& context)
      : exports(exports), freeArray(freeArray), deleteArray(deleteArray), request(request), context(context) {}
  template <class... Args>
  HRESULT invoke(const std::string_view symbol, const bool write, Args... args) {
    checkCanceled();
    const auto found = exports.find(symbol);
    if (found == exports.end() || !found->second)
      throw NativeFailure{ErrorKind::Unsupported, std::string(symbol), HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND), "The native export is unavailable"};
    using Function = HRESULT(__cdecl*)(Args...);
    const auto function = reinterpret_cast<Function>(found->second);
    if (write) dispatchedWrite = true;
    const auto result = function(args...);
    if (FAILED(result)) {
      const auto kind = write ? classifyWindowsUwfError(static_cast<std::uint32_t>(result), request)
                              : classifyWindowsUwfError(static_cast<std::uint32_t>(result), WindowsUwfErrorContext::Observation);
      throw NativeFailure{kind.value_or(ErrorKind::Failed), std::string(symbol), result, windowsErrorMessage(static_cast<std::uint32_t>(result))};
    }
    return result;
  }
  void checkCanceled() const {
    if (context.stop.stop_requested()) throw NativeFailure{ErrorKind::Canceled, {}, HRESULT_FROM_WIN32(ERROR_CANCELLED), "The UWF operation was canceled"};
  }
  const ExportMap& exports;
  NativeUwfProcedure freeArray;
  NativeUwfProcedure deleteArray;
  const Request& request;
  const Context& context;
  bool dispatchedWrite = false;
};
bool isCurrent(const Session session) { return session == Session::Current; }
std::wstring volumeId(const std::string& value) { return utf8ToWide(normalizeVolumeId(value)); }

Value perform(Calls& calls, const GetVolumeProperty& request);
Value perform(Calls& calls, const GetBoolean& request) {
  const auto& api = propertyApi(request.property, booleanApis);
  bool value = false;
  if (api.sessionGetter)
    calls.invoke(api.get, false, isCurrent(request.session), &value);
  else
    calls.invoke(api.get, false, &value);
  return value;
}
Value perform(Calls& calls, const SetBoolean& request) {
  calls.invoke(propertyApi(request.property, booleanApis).set, true, request.value);
  return std::monostate{};
}
Value perform(Calls& calls, const GetNumber& request) {
  const auto& api = propertyApi(request.property, numberApis);
  ULONG value = 0;
  if (api.sessionGetter)
    calls.invoke(api.get, false, isCurrent(request.session), &value);
  else
    calls.invoke(api.get, false, &value);
  return static_cast<std::uint32_t>(value);
}
Value perform(Calls& calls, const SetNumber& request) {
  calls.invoke(propertyApi(request.property, numberApis).set, true, static_cast<ULONG>(request.value));
  return std::monostate{};
}
Value perform(Calls& calls, const GetOverlayUsage&) {
  // Overlay usage queries can succeed while leaving one or both outputs
  // unwritten if underlying state reads fail.
  constexpr ULONG sentinel = std::numeric_limits<ULONG>::max();
  ULONG consumption = sentinel, available = sentinel;
  calls.invoke("UwfCfgGetOverlayInformation", false, &consumption, &available);
  if (consumption == sentinel || available == sentinel)
    throw NativeFailure{ErrorKind::Unavailable, "UwfCfgGetOverlayInformation", E_UNEXPECTED, "The native overlay usage getter did not populate both outputs"};
  return OverlayUsage{static_cast<std::uint32_t>(consumption), static_cast<std::uint32_t>(available)};
}
Volume readVolume(Calls& calls, const std::string& id, const Session session) {
  Volume volume;
  volume.id = id;
  const auto wideId = utf8ToWide(volume.id);
  const auto current = isCurrent(session);
  // Establish DLL-matched ownership before the call because the output buffer
  // may be allocated even when the lookup fails.
  DriveLetterOutput letter(calls.deleteArray);
  try {
    calls.invoke("UwfCfgGetDriveLetter", false, current, wideId.c_str(), letter.output());
    volume.driveLetter = letter.text();
  } catch (const NativeFailure& failure) {
    // GUID-only registration need not create the DriveLetter value. Other
    // fields below still have to confirm that this volume exists.
    if (failure.code != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) throw;
    volume.driveLetter = std::string{};
  }
  volume.protectedVolume = std::get<bool>(perform(calls, GetVolumeProperty{volume.id, VolumeProperty::Protected, session}));
  volume.bindByDriveLetter = std::get<bool>(perform(calls, GetVolumeProperty{volume.id, VolumeProperty::BindByDriveLetter, session}));
  return volume;
}
Value perform(Calls& calls, const GetVolumes& request) {
  StringArray array(calls.freeArray);
  calls.invoke("UwfCfgGetVolumes", false, isCurrent(request.session), array.output());
  std::vector<Volume> volumes;
  for (const auto& id : array.strings()) {
    calls.checkCanceled();
    const auto identity = parseVolumeId(id);
    if (!identity) throw NativeFailure{ErrorKind::Protocol, "UwfCfgGetVolumes", 0, "The native inventory returned an invalid volume identity"};
    volumes.push_back(readVolume(calls, *identity, request.session));
  }
  return VolumeInventory{std::move(volumes), true};
}
Value perform(Calls& calls, const GetVolume& request) {
  const auto id = normalizeVolumeId(request.volume);
  const auto wideId = utf8ToWide(id);
  const HRESULT exists = calls.invoke("UwfCfgDoesVolumeExist", false, isCurrent(request.session), wideId.c_str());
  if (exists != S_OK)
    throw NativeFailure{ErrorKind::Protocol, "UwfCfgDoesVolumeExist", exists, "The native volume existence check returned an unexpected status"};
  try {
    return readVolume(calls, id, request.session);
  } catch (NativeFailure& failure) {
    // Volume existence was already confirmed; a missing required property leaf
    // must not masquerade as whole-volume absence.
    if (failure.kind == ErrorKind::NotFound) {
      failure.kind = ErrorKind::Protocol;
      failure.detail = "The native volume exists, but a required volume property is missing";
    }
    throw;
  }
}
Value perform(Calls& calls, const AddVolume& request) {
  const auto id = volumeId(request.volume);
  // The native API derives drive-letter metadata from the volume GUID itself.
  try {
    calls.invoke("UwfCfgAddVolume", true, id.c_str());
  } catch (NativeFailure& failure) {
    // Volume registration returns E_FAIL when the volume is already registered
    // for the next session; confirm existence to classify as Conflict with no effect.
    if (failure.code == E_FAIL) {
      if (const auto found = calls.exports.find("UwfCfgDoesVolumeExist"); found != calls.exports.end() && found->second) {
        using DoesVolumeExist = HRESULT(__cdecl*)(bool, const wchar_t*);
        if (reinterpret_cast<DoesVolumeExist>(found->second)(false, id.c_str()) == S_OK) {
          calls.dispatchedWrite = false;
          failure.kind = ErrorKind::Conflict;
        }
      }
    }
    throw;
  }
  return std::monostate{};
}
Value perform(Calls& calls, const RemoveVolume& request) {
  const auto id = volumeId(request.volume);
  calls.invoke("UwfCfgRemoveVolume", true, id.c_str());
  return std::monostate{};
}
Value perform(Calls& calls, const SetVolume& request) {
  const auto id = volumeId(request.volume);
  calls.invoke(volumeSetter(request.property), true, id.c_str(), request.value);
  return std::monostate{};
}
Value perform(Calls& calls, const GetFileExclusions& request) {
  const auto id = volumeId(request.volume);
  StringArray array(calls.freeArray);
  calls.invoke("UwfCfgGetFileExclusions", false, isCurrent(request.session), id.c_str(), array.output());
  return array.strings();
}
Value perform(Calls& calls, const EditFileExclusion& request) {
  const auto id = volumeId(request.volume);
  const auto symbol = exclusionExport(request.action, false);
  const auto path = utf8ToWide(request.path);
  calls.invoke(symbol, true, id.c_str(), path.c_str());
  return std::monostate{};
}
Value perform(Calls&, const FindFileExclusion&) { throw std::logic_error("File exclusion lookup must use the backend's list derivation"); }
Value perform(Calls& calls, const GetRegistryExclusions& request) {
  StringArray array(calls.freeArray);
  calls.invoke("UwfCfgGetRegExclusions", false, isCurrent(request.session), array.output());
  return array.strings();
}
Value perform(Calls& calls, const EditRegistryExclusion& request) {
  const auto symbol = exclusionExport(request.action, true);
  const auto key = utf8ToWide(request.key);
  calls.invoke(symbol, true, key.c_str());
  return std::monostate{};
}
Value perform(Calls&, const FindRegistryExclusion&) { throw std::logic_error("Registry exclusion lookup must use the backend's list derivation"); }
template <class R>
Value commitFile(Calls& calls, const R& request, const std::string_view symbol) {
  const auto id = volumeId(request.volume), path = utf8ToWide(request.path);
  calls.invoke(symbol, true, id.c_str(), path.c_str());
  return std::monostate{};
}
Value perform(Calls& calls, const CommitFile& request) {
  // CUwfManagement::CommitFile resolves an empty DriveLetter against the
  // process working drive and silently returns S_OK without committing.
  if (calls.context.facts) {
    if (const auto* current = findVolumeFacts(calls.context.facts->current, request.volume); current && current->driveLetter && current->driveLetter->empty()) {
      throw NativeFailure{ErrorKind::Unsupported, "UwfCfgCommitFile", HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED),
                          "Native CommitFile requires a configured Current drive letter"};
    }
  }
  return commitFile(calls, request, "UwfCfgCommitFile");
}
Value perform(Calls& calls, const CommitFileDeletion& request) {
  // Native file deletion requires a configured DriveLetter and fails with
  // ERROR_FILE_NOT_FOUND on GUID-only registrations without modifying disk or
  // overlay state. Classify as Unsupported with Effect::None so FallbackUwf
  // routes GUID-only deletions to WMI.
  if (calls.context.facts) {
    if (const auto* current = findVolumeFacts(calls.context.facts->current, request.volume); current && current->driveLetter && current->driveLetter->empty()) {
      throw NativeFailure{ErrorKind::Unsupported, "UwfCfgCommitFileDeletion", HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED),
                          "Native CommitFileDeletion requires a configured Current drive letter"};
    }
  }
  const auto id = volumeId(request.volume), path = utf8ToWide(request.path);
  try {
    calls.invoke("UwfCfgCommitFileDeletion", true, id.c_str(), path.c_str());
    return std::monostate{};
  } catch (NativeFailure& failure) {
    if (failure.code == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) && calls.deleteArray) {
      const auto existsIt = calls.exports.find("UwfCfgDoesVolumeExist");
      const auto letterIt = calls.exports.find("UwfCfgGetDriveLetter");
      if (existsIt != calls.exports.end() && existsIt->second && letterIt != calls.exports.end() && letterIt->second) {
        using DoesVolumeExist = HRESULT(__cdecl*)(bool, const wchar_t*);
        using GetDriveLetter = HRESULT(__cdecl*)(bool, const wchar_t*, wchar_t**);
        if (reinterpret_cast<DoesVolumeExist>(existsIt->second)(true, id.c_str()) == S_OK) {
          DriveLetterOutput letter(calls.deleteArray);
          const HRESULT letterHr = reinterpret_cast<GetDriveLetter>(letterIt->second)(true, id.c_str(), letter.output());
          const bool missingLetter = letterHr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || (SUCCEEDED(letterHr) && letter.text().empty());
          if (missingLetter) {
            calls.dispatchedWrite = false;
            failure.kind = ErrorKind::Unsupported;
            failure.detail = "Native CommitFileDeletion requires a configured Current drive letter";
          }
        }
      }
    }
    throw;
  }
}
template <class R>
Value commitRegistry(Calls& calls, const R& request, const std::string_view symbol) {
  const auto key = utf8ToWide(request.key);
  const auto value = request.valueName ? utf8ToWide(*request.valueName) : std::wstring{};
  // Both C exports require a non-null value pointer, including key deletion
  // (valueOperation=false). The boolean selects the key/value operation.
  calls.invoke(symbol, true, request.valueName.has_value(), key.c_str(), value.c_str());
  return std::monostate{};
}
Value perform(Calls& calls, const CommitRegistry& request) { return commitRegistry(calls, request, "UwfCfgCommitRegistry"); }
Value perform(Calls& calls, const CommitRegistryDeletion& request) { return commitRegistry(calls, request, "UwfCfgCommitRegistryDeletion"); }
Value perform(Calls&, const GetOverlayFiles&) { throw std::logic_error("Native overlay enumeration is unsupported"); }
Value perform(Calls& calls, const GetSwapfileSize& request) {
  const auto id = volumeId(request.volume);
  ULONG value = 0;
  calls.invoke("UwfCfgGetVolumeSwapfileSize", false, isCurrent(request.session), id.c_str(), &value);
  return static_cast<std::uint32_t>(value);
}
Value perform(Calls& calls, const CreateSwapfile& request) {
  const auto id = volumeId(request.volume);
  calls.invoke("UwfCfgSetVolumeSwapfileSize", true, id.c_str(), ULONG{1});
  return std::monostate{};
}
template <class R>
  requires(std::is_same_v<R, SetOverlayOption> || isAllVolumeProtectionRequest<R>)
Value perform(Calls&, const R&) {
  throw std::logic_error("This operation must use the UWF abstraction");
}
Value perform(Calls& calls, const GetVolumeProperty& request) {
  const auto id = volumeId(request.volume);
  bool value = false;
  const auto symbol = request.property == VolumeProperty::Protected ? "UwfCfgGetVolumeProtected" : "UwfCfgGetVolumeBindByDriveLetter";
  calls.invoke(symbol, false, isCurrent(request.session), id.c_str(), &value);
  return value;
}
Value perform(Calls& calls, const ResetSettings&) {
  calls.invoke("UwfCfgResetSettings", true);
  return std::monostate{};
}
Value perform(Calls&, const UpdateWindows&) { throw std::logic_error("Native Windows servicing updates are unsupported"); }
Value perform(Calls& calls, const Power& request) {
  calls.invoke(powerExport(request.action), true);
  return std::monostate{};
}
}  // namespace

NativeUwfBackend::NativeUwfBackend() : NativeUwfBackend(systemBindings()) {}
NativeUwfBackend::NativeUwfBackend(NativeUwfBindings bindings) : m_bindings(std::move(bindings)) {
  if (!m_bindings.resolveExport) return;
  const auto cache = [this](const std::string_view symbol) {
    if (!symbol.empty()) m_exports.emplace(symbol, m_bindings.resolveExport(symbol));
  };
  for (const auto& api : booleanApis) {
    cache(api.get);
    cache(api.set);
  }
  for (const auto& api : numberApis) {
    cache(api.get);
    cache(api.set);
  }
  for (const auto* symbol : otherExports) cache(symbol);
  if (m_bindings.resolveImport) {
    m_free = m_bindings.resolveImport(arrayFreeImport);
    m_deleteArray = m_bindings.resolveImport(arrayDeleteImport);
  }
}
std::string NativeUwfBackend::name() const { return std::string(backendName); }
Capability NativeUwfBackend::probeImpl(const Request& request) const {
  if (!m_bindings.resolveExport) {
    const auto code = static_cast<std::uint32_t>(m_bindings.unavailableCode);
    const bool absentModule = code == ERROR_MOD_NOT_FOUND || code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND || code == ERROR_PROC_NOT_FOUND;
    return {absentModule ? Support::Unsupported : Support::Unavailable,
            m_bindings.unavailableReason.empty() ? "The UWF native module is unavailable" : m_bindings.unavailableReason};
  }
#if defined(_M_X64) || defined(__x86_64__)
  constexpr bool kVerifiedX64Abi = true;
#else
  constexpr bool kVerifiedX64Abi = false;
#endif
  if constexpr (!kVerifiedX64Abi) return {Support::Unsupported, "The native ABI has only been verified for Windows x64"};
  const auto required = requirements(request);
  if (!required.unsupported.empty()) return {Support::Unsupported, required.unsupported};
  for (const auto symbol : required.exports) {
    const auto found = m_exports.find(symbol);
    if (found == m_exports.end() || !found->second) return {Support::Unsupported, "Missing native export: " + std::string(symbol)};
  }
  const auto* boolean = std::get_if<GetBoolean>(&request);
  if (boolean && boolean->property == BooleanProperty::PersistTscal && !m_bindings.supportsTscalObservation)
    return {Support::Unsupported, "The native TSCAL getter has a known unmatched critical-section leave"};
  if (required.stringArray && !m_free) return {Support::Unsupported, "The native string-array allocator cannot be matched to its deallocator"};
  if (required.driveLetter && !m_deleteArray) return {Support::Unsupported, "The native drive-letter allocator cannot be matched to its deallocator"};
  return {Support::Supported, {}};
}
Response NativeUwfBackend::dispatch(const Request& request, const Context& context) const {
  const auto attachUnavailable = [&](Response response) {
    if (response.failure && response.failure->diagnostics.empty() && m_bindings.unavailableCode != 0)
      response.failure->diagnostics.push_back({name(), operationName(request), m_bindings.unavailableCode, m_bindings.unavailableReason});
    return response;
  };
  const auto capability = probeImpl(request);
  if (capability.support != Support::Supported)
    return attachUnavailable(Response::fail(capability.support == Support::Unavailable ? ErrorKind::Unavailable : ErrorKind::Unsupported, capability.reason,
                                            Effect::None, {{name(), operationName(request), m_bindings.unavailableCode, capability.reason}}));
  Calls calls(m_exports, m_free, m_deleteArray, request, context);
  try {
    calls.checkCanceled();
    auto value = std::visit([&calls](const auto& item) { return perform(calls, item); }, request);
    const auto effect = calls.dispatchedWrite ? Effect::Confirmed : Effect::None;
    return {std::move(value), {}, effect, {}};
  } catch (const Error& error) {
    const auto& failure = error.failure();
    return attachUnavailable(Response::fail(failure.kind, failure.message, calls.dispatchedWrite ? Effect::Uncertain : failure.effect, failure.diagnostics));
  } catch (const NativeFailure& error) {
    return attachUnavailable(Response::fail(error.kind, error.detail, calls.dispatchedWrite ? Effect::Uncertain : Effect::None,
                                            {{name(), error.operation.empty() ? operationName(request) : error.operation, error.code, error.detail}}));
  } catch (const WindowsSystemError& error) {
    const auto code = HRESULT_FROM_WIN32(static_cast<DWORD>(error.code().value()));
    const auto kind = classifyWindowsUwfError(static_cast<std::uint32_t>(code), WindowsUwfErrorContext::Observation).value_or(ErrorKind::Failed);
    return attachUnavailable(Response::fail(kind, error.what(), calls.dispatchedWrite ? Effect::Uncertain : Effect::None,
                                            {{name(), "convert native output text", code, error.what()}}));
  } catch (const std::bad_alloc& error) {
    return attachUnavailable(Response::fail(ErrorKind::ResourceExhausted, error.what(), calls.dispatchedWrite ? Effect::Uncertain : Effect::None));
  } catch (const std::invalid_argument& error) {
    return attachUnavailable(Response::fail(ErrorKind::InvalidArgument, error.what(), calls.dispatchedWrite ? Effect::Uncertain : Effect::None));
  } catch (const std::exception& error) {
    return attachUnavailable(Response::fail(ErrorKind::Failed, error.what(), calls.dispatchedWrite ? Effect::Uncertain : Effect::None));
  }
}
}  // namespace uwf::windows::backends
