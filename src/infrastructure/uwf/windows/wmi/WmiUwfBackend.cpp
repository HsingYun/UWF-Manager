// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/uwf/windows/wmi/WmiUwfBackend.h"

#include <mi.h>

#include <array>
#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

#include "foundation/paths/DriveLetter.h"
#include "foundation/text/StringUtil.h"
#include "infrastructure/uwf/errors/WindowsUwfError.h"
#include "infrastructure/windows/management/wmi/WmiError.h"
#include "infrastructure/windows/management/wmi/WmiException.h"
#include "infrastructure/windows/management/wmi/WmiRowUtil.h"

namespace uwf::windows::backends {
struct WmiCurrentIdentities {
  std::mutex mutex;
  std::map<std::string, std::string> volumes;  // Configured Current GUID to object path.

  void forget(const std::string& id, const std::string& path) {
    const std::scoped_lock lock(mutex);
    const auto entry = volumes.find(id);
    if (entry != volumes.end() && entry->second == path) volumes.erase(entry);
  }
};

struct WmiRefreshClasses {
  struct ObservedClass {
    std::optional<wmi::WmiClassStatus> status;
    std::optional<std::vector<wmi::WmiRow>> rows;
  };
  std::map<std::string, ObservedClass> classes;
  std::map<std::pair<compat::Session, std::string>, std::optional<wmi::WmiRow>> exactVolumes;
};

namespace {
using namespace compat;
using wmi::WmiOperations;
using wmi::WmiRow;
using wmi::WmiValue;

constexpr std::string_view backendName = "WMI";
constexpr std::string_view filterClass = "UWF_Filter";
constexpr std::string_view overlayClass = "UWF_Overlay";
constexpr std::string_view overlayConfigClass = "UWF_OverlayConfig";
constexpr std::string_view volumeClass = "UWF_Volume";
constexpr std::string_view registryClass = "UWF_RegistryFilter";
constexpr std::string_view servicingClass = "UWF_Servicing";

struct EntryPoint {
  std::string_view className;
  std::string unsupported;
};

struct PropertyBinding {
  std::string_view className{};
  std::string_view field{};
  std::string_view nextField{};
  bool sessionInstance = false;
  std::string_view unsupported{};

  [[nodiscard]] EntryPoint entryPoint() const { return {className, std::string(unsupported)}; }
  [[nodiscard]] std::optional<Session> instanceSession(const Session session) const { return sessionInstance ? std::optional{session} : std::nullopt; }
  [[nodiscard]] std::string fieldName(const Session session) const { return std::string(session == Session::Next && !nextField.empty() ? nextField : field); }
};
struct BooleanPropertyMapping {
  BooleanProperty property;
  PropertyBinding binding;
  std::string_view enableMethod{};
  std::string_view disableMethod{};
};
struct NumberPropertyMapping {
  NumberProperty property;
  PropertyBinding binding;
  std::string_view setter{};
  std::string_view parameter{};
  bool setterReturnsHresult = false;
};

// Session fields and session-selected instances are distinct WMI storage forms.
// Only static property metadata belongs here; HORM and persistence writes retain their own handlers.
constexpr std::array booleanProperties{
    BooleanPropertyMapping{.property = BooleanProperty::FilterEnabled,
                           .binding = {.className = filterClass, .field = "CurrentEnabled", .nextField = "NextEnabled"},
                           .enableMethod = "Enable",
                           .disableMethod = "Disable"},
    BooleanPropertyMapping{.property = BooleanProperty::ShutdownPending, .binding = {.className = filterClass, .field = "ShutdownPending"}},
    BooleanPropertyMapping{.property = BooleanProperty::HormEnabled, .binding = {.className = filterClass, .field = "HORMEnabled"}},
    BooleanPropertyMapping{.property = BooleanProperty::ServicingEnabled,
                           .binding = {.className = servicingClass, .field = "ServicingEnabled", .sessionInstance = true},
                           .enableMethod = "Enable",
                           .disableMethod = "Disable"},
    BooleanPropertyMapping{.property = BooleanProperty::PersistDomainSecretKey,
                           .binding = {.className = registryClass, .field = "PersistDomainSecretKey", .sessionInstance = true}},
    BooleanPropertyMapping{.property = BooleanProperty::PersistTscal,
                           .binding = {.className = registryClass, .field = "PersistTSCAL", .sessionInstance = true}},
    BooleanPropertyMapping{.property = BooleanProperty::OverlayCommit, .binding = {.unsupported = "WMI has no OverlayCommit entry point"}},
    BooleanPropertyMapping{.property = BooleanProperty::RegistryChangesAlwaysPersisted,
                           .binding = {.unsupported = "RegistryChangesAlwaysPersisted is a derived read-only observation"}}};
constexpr std::array numberProperties{
    NumberPropertyMapping{.property = NumberProperty::OverlayType,
                          .binding = {.className = overlayConfigClass, .field = "Type", .sessionInstance = true},
                          .setter = "SetType",
                          .parameter = "type"},
    NumberPropertyMapping{.property = NumberProperty::MaximumOverlaySize,
                          .binding = {.className = overlayConfigClass, .field = "MaximumSize", .sessionInstance = true},
                          .setter = "SetMaximumSize",
                          .parameter = "size"},
    NumberPropertyMapping{.property = NumberProperty::WarningThreshold,
                          .binding = {.className = overlayClass, .field = "WarningOverlayThreshold"},
                          .setter = "SetWarningThreshold",
                          .parameter = "size",
                          .setterReturnsHresult = true},
    NumberPropertyMapping{.property = NumberProperty::CriticalThreshold,
                          .binding = {.className = overlayClass, .field = "CriticalOverlayThreshold"},
                          .setter = "SetCriticalThreshold",
                          .parameter = "size",
                          .setterReturnsHresult = true},
    NumberPropertyMapping{.property = NumberProperty::OverlayFlags, .binding = {.unsupported = "WMI has no OverlayFlags entry point"}},
    NumberPropertyMapping{.property = NumberProperty::ResetPersistentState, .binding = {.unsupported = "WMI has no ResetPersistentState entry point"}},
    NumberPropertyMapping{.property = NumberProperty::ResetPersistentStateSavedMode,
                          .binding = {.unsupported = "WMI has no ResetPersistentStateSavedMode entry point"}}};

template <typename Property, typename Mapping, std::size_t Size>
consteval bool completePropertyMappings(const std::array<Mapping, Size>& mappings) {
  if (Size != static_cast<std::size_t>(Property::Count)) return false;
  for (std::size_t index = 0; index < Size; ++index)
    if (mappings[index].property != static_cast<Property>(index)) return false;
  return true;
}
static_assert(completePropertyMappings<BooleanProperty>(booleanProperties));
static_assert(completePropertyMappings<NumberProperty>(numberProperties));

template <typename Property, typename Mapping, std::size_t Size>
constexpr const Mapping& propertyMapping(const Property property, const std::array<Mapping, Size>& mappings) {
  return mappings[static_cast<std::size_t>(property)];
}

EntryPoint entryPoint(const Request& request) {
  return std::visit(
      [](const auto& value) -> EntryPoint {
        using R = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<R, GetBoolean> || std::is_same_v<R, SetBoolean>)
          return propertyMapping(value.property, booleanProperties).binding.entryPoint();
        else if constexpr (std::is_same_v<R, GetNumber> || std::is_same_v<R, SetNumber>)
          return propertyMapping(value.property, numberProperties).binding.entryPoint();
        else if constexpr (std::is_same_v<R, GetOverlayUsage> || std::is_same_v<R, GetOverlayFiles>)
          return {overlayClass, {}};
        else if constexpr (std::is_same_v<R, GetVolumes>)
          return {volumeClass, {}};
        else if constexpr (std::is_same_v<R, RemoveVolume>)
          return {{}, "WMI has no volume removal entry point"};
        else if constexpr (std::is_same_v<R, GetSwapfileSize> || std::is_same_v<R, CreateSwapfile>)
          return {{}, "WMI does not expose the volume swapfile setting"};
        else if constexpr (std::is_same_v<R, EditFileExclusion>) {
          if (value.action == ExclusionAction::Clear) return {{}, "Exclusion clearing is composed by the shared configuration command"};
          return {volumeClass, {}};
        } else if constexpr (std::is_same_v<R, EditRegistryExclusion>) {
          if (value.action == ExclusionAction::Clear) return {{}, "Exclusion clearing is composed by the shared configuration command"};
          return {registryClass, {}};
        } else if constexpr (std::is_same_v<R, FindFileExclusion> || std::is_same_v<R, FindRegistryExclusion>)
          return {{}, "Exclusion lookup is derived from this backend's scoped list"};
        else if constexpr (std::is_same_v<R, GetRegistryExclusions> || std::is_same_v<R, CommitRegistry> || std::is_same_v<R, CommitRegistryDeletion>)
          return {registryClass, {}};
        else if constexpr (std::is_same_v<R, ResetSettings> || std::is_same_v<R, Power>)
          return {filterClass, {}};
        else if constexpr (std::is_same_v<R, UpdateWindows>)
          return {servicingClass, {}};
        else if constexpr (std::is_same_v<R, SetOverlayOption> || isAllVolumeProtectionRequest<R>)
          return {{}, "This command requires configuration composition"};
        else
          return {volumeClass, {}};
      },
      request);
}

struct ClassQueries {
  WmiOperations& operations;
  WmiRefreshClasses* refresh;
  std::stop_token stop = {};

  const std::vector<WmiRow>& rows(const std::string& name, std::vector<WmiRow>& scratch) const {
    const auto fetch = [&] { return operations.queryInstances("SELECT * FROM " + name, stop); };
    if (!refresh) {
      scratch = fetch();
      return scratch;
    }
    auto& observed = refresh->classes[name].rows;
    if (!observed) observed = fetch();
    return *observed;
  }

  wmi::WmiClassStatus status(const std::string& name) const {
    if (!refresh) return operations.classStatus(name);
    auto& observed = refresh->classes[name].status;
    if (!observed) observed = operations.classStatus(name);
    return *observed;
  }
};

std::string pathOf(const WmiRow& row) { return wmi::row::requireString(row, "__PATH", wmi::row::EmptyString::Reject); }

WmiRow readInstance(const ClassQueries& queries, const std::string_view className, const std::optional<Session> session = {}) {
  std::vector<WmiRow> scratch;
  const auto& rows = queries.rows(std::string(className), scratch);
  std::optional<WmiRow> selected;
  for (const auto& row : rows) {
    if (session && wmi::row::requireBool(row, "CurrentSession") != (*session == Session::Current)) continue;
    if (selected) throw wmi::WmiProtocolError("read " + std::string(className), "provider returned duplicate instances");
    (void)pathOf(row);
    selected = row;
  }
  if (!selected) throw wmi::WmiProtocolError("read " + std::string(className), "enumeration returned no requested instance; it cannot establish absence");
  return std::move(*selected);
}

bool readBoolean(const ClassQueries& queries, const GetBoolean& request) {
  const auto& binding = propertyMapping(request.property, booleanProperties).binding;
  const auto row = readInstance(queries, binding.className, binding.instanceSession(request.session));
  return wmi::row::requireBool(row, binding.fieldName(request.session));
}

std::uint32_t readNumber(const ClassQueries& queries, const GetNumber& request) {
  const auto& binding = propertyMapping(request.property, numberProperties).binding;
  return wmi::row::requireUInt(readInstance(queries, binding.className, binding.instanceSession(request.session)), binding.fieldName(request.session));
}

struct VolumeLocator {
  WmiRow row;
  std::string id;
};

// WMI volume enumeration may emit a null or empty VolumeName when an unrelated
// row's GUID resolution fails; missing, wrong-type, or non-empty non-GUID values
// are protocol errors.
std::optional<std::string> optionalVolumeIdentity(const WmiRow& row, const char* context) {
  const auto nameIt = row.find("VolumeName");
  if (nameIt == row.end()) throw wmi::WmiDecodeError(context, "VolumeName is missing");
  if (!nameIt->second.isValid()) return std::nullopt;
  const auto rawName = wmi::row::requireString(row, "VolumeName", wmi::row::EmptyString::Allow);
  if (rawName.empty()) return std::nullopt;
  const auto identity = parseVolumeId(rawName);
  if (!identity) throw wmi::WmiDecodeError(context, "VolumeName is not a volume GUID");
  return identity;
}

VolumeLocator decodeVolumeLocator(WmiRow row) {
  (void)pathOf(row);
  const auto identity = parseVolumeId(wmi::row::requireString(row, "VolumeName", wmi::row::EmptyString::Reject));
  if (!identity) throw wmi::WmiDecodeError("resolve UWF volume", "VolumeName is not a volume GUID");
  return {std::move(row), *identity};
}

bool isConfiguredVolume(const WmiRow& row, const Session session) {
  if (session != Session::Current) return true;
  const auto protection = row.find("Protected");
  if (protection == row.end()) throw wmi::WmiDecodeError("resolve UWF volume", "Current Protected presence is missing");
  // MI presence distinguishes configured Current instances from synthetic rows.
  return protection->second.isValid();
}

std::optional<VolumeLocator> findVolume(const ClassQueries& queries, const std::string& id, const Session session, WmiCurrentIdentities* current = nullptr) {
  const auto normalized = normalizeVolumeId(id);
  const auto resolvePath = [&](const std::string& path, WmiCurrentIdentities* cache) -> std::optional<VolumeLocator> {
    // CurrentSession=TRUE GetInstance can succeed with zero instances for
    // unconfigured, non-protectable, or offline volumes instead of returning NotFound.
    std::optional<WmiRow> row;
    if (session == Session::Current) {
      row = queries.operations.findObject(path);
      if (!row) {
        if (cache) cache->forget(normalized, path);
        return {};
      }
    } else {
      row = queries.operations.getObject(path);
    }
    auto observed = decodeVolumeLocator(std::move(*row));
    const bool matchesSession = wmi::row::requireBool(observed.row, "CurrentSession") == (session == Session::Current);
    if (!matchesSession || observed.id != normalized) {
      if (cache) cache->forget(normalized, path);
      throw wmi::WmiProtocolError("resolve UWF volume", "the locator returned a different volume identity or session");
    }
    if (isConfiguredVolume(observed.row, session)) return observed;
    if (cache) cache->forget(normalized, path);
    return {};
  };
  if (session == Session::Current && current && !queries.refresh) {
    std::optional<std::string> cached;
    {
      const std::scoped_lock lock(current->mutex);
      if (const auto found = current->volumes.find(normalized); found != current->volumes.end()) cached = found->second;
    }
    if (cached) {
      try {
        if (auto found = resolvePath(*cached, current)) return found;
      } catch (const wmi::WmiException& error) {
        if (!error.hasCode(wmi::WmiErrorCode::NotFound)) throw;
        // A missing cached object does not prove GUID absence; resolve the identity again.
        current->forget(normalized, *cached);
      }
    }
  }
  std::vector<WmiRow> scratch;
  const auto& rows = queries.rows(std::string(volumeClass), scratch);
  std::optional<VolumeLocator> selected;
  std::map<std::string, std::string> observedCache;
  std::set<std::string> ambiguousCache;
  const bool updateCache = session == Session::Current && current && !queries.refresh;
  for (const auto& row : rows) {
    std::optional<std::string> identity;
    try {
      if (wmi::row::requireBool(row, "CurrentSession") != (session == Session::Current)) continue;
      identity = optionalVolumeIdentity(row, "resolve UWF volume");
    } catch (const wmi::WmiDecodeError&) {
      // Isolate unrelated corrupted rows so another valid volume can still be resolved.
      continue;
    }
    if (!identity) continue;
    if (*identity == normalized) {
      if (!isConfiguredVolume(row, session)) continue;
      const auto objectPath = pathOf(row);
      if (selected) throw wmi::WmiProtocolError("resolve UWF volume", "multiple WMI instances identify the requested volume");
      selected = VolumeLocator{row, *identity};
      if (updateCache && !observedCache.emplace(*identity, objectPath).second) ambiguousCache.insert(*identity);
    } else if (updateCache) {
      try {
        if (!isConfiguredVolume(row, session)) continue;
        const auto objectPath = pathOf(row);
        if (!observedCache.emplace(*identity, objectPath).second) ambiguousCache.insert(*identity);
      } catch (const wmi::WmiDecodeError&) {
      }
    }
  }
  if (updateCache) {
    for (const auto& dup : ambiguousCache) observedCache.erase(dup);
    const std::scoped_lock lock(current->mutex);
    current->volumes = std::move(observedCache);
  }
  if (selected) return selected;

  if (queries.refresh) {
    if (const auto cached = queries.refresh->exactVolumes.find({session, normalized}); cached != queries.refresh->exactVolumes.end()) {
      if (!cached->second) return {};
      return VolumeLocator{*cached->second, normalized};
    }
  }

  // Enumeration may omit rows after a provider failure. Use GetInstance to
  // establish exact GUID absence; all MOF keys are required, and empty
  // DriveLetter selects the VolumeName route instead of a mount lookup.
  const auto path = std::string(volumeClass) + ".CurrentSession=" + (session == Session::Current ? "TRUE" : "FALSE") +
                    ",DriveLetter=\"\",VolumeName=\"Volume{" + normalized + "}\"";
  try {
    auto resolved = resolvePath(path, nullptr);
    if (queries.refresh) queries.refresh->exactVolumes.emplace(std::pair{session, normalized}, resolved ? std::optional{resolved->row} : std::nullopt);
    return resolved;
  } catch (const wmi::WmiException& error) {
    if (error.hasCode(wmi::WmiErrorCode::NotFound)) {
      if (queries.refresh) queries.refresh->exactVolumes.emplace(std::pair{session, normalized}, std::nullopt);
      return {};
    }
    throw;
  }
}

VolumeLocator requireVolume(const ClassQueries& queries, const std::string& id, const Session session, WmiCurrentIdentities* current = nullptr) {
  auto found = findVolume(queries, id, session, current);
  if (!found)
    throw wmi::WmiInfrastructureError(static_cast<std::int32_t>(wmi::WmiErrorCode::NotFound), "resolve UWF volume",
                                      "volume is not registered in the requested session");
  return std::move(*found);
}

std::optional<std::string> optionalDriveLetter(const WmiRow& row, const char* context) {
  const auto found = row.find("DriveLetter");
  if (found == row.end() || !found->second.isValid()) return std::nullopt;
  auto value = wmi::row::requireString(row, "DriveLetter", wmi::row::EmptyString::Allow);
  if (!value.empty() && !drive::isDriveLetter(value)) throw wmi::WmiDecodeError(context, "DriveLetter is invalid");
  return value;
}

std::optional<bool> optionalCommitPending(const WmiRow& row) {
  const auto found = row.find("CommitPending");
  if (found == row.end() || !found->second.isValid()) return std::nullopt;
  return wmi::row::requireBool(row, "CommitPending");
}

Volume decodeVolume(const WmiRow& row, const std::string& id, const char* context) {
  return {id, optionalDriveLetter(row, context), wmi::row::requireBool(row, "Protected"), wmi::row::requireBool(row, "BindByDriveLetter"),
          optionalCommitPending(row)};
}

VolumeInventory readVolumes(const ClassQueries& queries, const Session session, WmiCurrentIdentities* current) {
  std::vector<WmiRow> scratch;
  const auto& rows = queries.rows(std::string(volumeClass), scratch);
  std::vector<Volume> result;
  std::map<std::string, std::string> observedPaths;
  for (const auto& row : rows) {
    if (wmi::row::requireBool(row, "CurrentSession") != (session == Session::Current)) continue;
    if (!isConfiguredVolume(row, session)) continue;
    const auto identity = optionalVolumeIdentity(row, "enumerate UWF_Volume");
    if (!identity) continue;
    const auto objectPath = pathOf(row);
    if (!observedPaths.emplace(*identity, objectPath).second)
      throw wmi::WmiProtocolError("enumerate UWF_Volume", "multiple WMI instances identify the same volume");
    result.push_back(decodeVolume(row, *identity, "enumerate UWF_Volume"));
  }
  // Publish Current identity paths only after every row, DriveLetter, and duplicate check succeeds.
  if (session == Session::Current && current) {
    const std::scoped_lock lock(current->mutex);
    current->volumes = std::move(observedPaths);
  }
  // WMI enumeration may omit configured rows (empty/null VolumeName or provider failure);
  // mark the inventory partial so callers confirm absent GUIDs via exact lookup.
  return {std::move(result), false};
}

WmiRow registryInputs(const std::string& key) { return {{"RegistryKey", WmiValue::fromString(key)}}; }

std::vector<std::string> exclusions(const WmiOperations& operations, const WmiRow& target, const bool registry) {
  const auto output = operations.callMethodRead(pathOf(target), "GetExclusions");
  return wmi::row::readArrayOutput<std::string>(output, registry ? "ExcludedKeys" : "ExcludedFiles", [registry](const WmiRow& item) {
    return wmi::row::requireEmbeddedString(item, registry ? "RegistryKey" : "FileName");
  });
}

Effect effectOf(const wmi::WriteEffect effect) {
  switch (effect) {
    case wmi::WriteEffect::None:
      return Effect::None;
    case wmi::WriteEffect::Uncertain:
      return Effect::Uncertain;
  }
  return Effect::Uncertain;
}
ReadCompletion completionOf(const wmi::ReadCompletion completion) {
  switch (completion) {
    case wmi::ReadCompletion::NotDispatched:
      return ReadCompletion::NotDispatched;
    case wmi::ReadCompletion::ProviderCompleted:
      return ReadCompletion::ProviderCompleted;
    case wmi::ReadCompletion::Unknown:
      return ReadCompletion::Unknown;
  }
  return ReadCompletion::Unknown;
}

ErrorKind miErrorKind(const std::uint32_t result, const Request& request) {
  switch (result) {
    case MI_RESULT_ACCESS_DENIED:
      return ErrorKind::AccessDenied;
    case MI_RESULT_INVALID_PARAMETER:
      return ErrorKind::InvalidArgument;
    case MI_RESULT_NOT_FOUND:
      return ErrorKind::NotFound;
    case MI_RESULT_NOT_SUPPORTED:
      return isBusinessNotSupportedConflict(request) ? ErrorKind::Conflict : ErrorKind::Unsupported;
    case MI_RESULT_ALREADY_EXISTS:
    case MI_RESULT_METHOD_NOT_AVAILABLE:  // UWF maps E_ILLEGAL_METHOD_CALL to this result.
      return ErrorKind::Conflict;
    case MI_RESULT_SERVER_LIMITS_EXCEEDED:
      return ErrorKind::ResourceExhausted;
    default:
      return ErrorKind::Failed;
  }
}

ErrorKind errorKind(const wmi::WmiException& error, const Request& request) {
  using Code = wmi::WmiErrorCode;
  if (const auto* provider = dynamic_cast<const wmi::WmiProviderError*>(&error)) {
    // The two threshold setters publish Finalize's HRESULT in ReturnValue.
    const auto* setter = std::get_if<SetNumber>(&request);
    if (setter && propertyMapping(setter->property, numberProperties).setterReturnsHresult)
      return classifyWindowsUwfError(provider->returnValue(), request).value_or(ErrorKind::Failed);
    return miErrorKind(provider->returnValue(), request);
  }
  if (dynamic_cast<const wmi::WmiProtocolError*>(&error) || dynamic_cast<const wmi::WmiDecodeError*>(&error)) return ErrorKind::Protocol;
  if (error.hasCode(Code::NotSupported)) return isBusinessNotSupportedConflict(request) ? ErrorKind::Conflict : ErrorKind::Unsupported;
  if (error.hasCode(Code::InvalidClass) || error.hasCode(Code::InvalidMethod) || error.hasCode(Code::MethodNotImplemented) ||
      error.hasCode(Code::InvalidProperty) || error.hasCode(Code::MethodDisabled))
    return ErrorKind::Unsupported;
  if (error.hasCode(Code::AccessDenied) || error.hasCode(Code::PrivilegeNotHeld) || error.code() == std::errc::permission_denied)
    return ErrorKind::AccessDenied;
  if (error.hasCode(Code::NotFound)) return ErrorKind::NotFound;
  if (error.hasCode(Code::InvalidParameter) || error.hasCode(Code::InvalidMethodParameters) || error.hasCode(Code::ValueOutOfRange))
    return ErrorKind::InvalidArgument;
  if (error.hasCode(Code::CallCancelled) || error.code() == std::errc::operation_canceled) return ErrorKind::Canceled;
  if (error.hasCode(Code::OutOfMemory) || error.hasCode(Code::OutOfDiskSpace) || error.hasCode(Code::QuotaViolation)) return ErrorKind::ResourceExhausted;
  if (error.hasCode(Code::AlreadyExists)) return ErrorKind::Conflict;
  if (error.code().category() == wmi::wmiErrorCategory()) {
    const auto raw = static_cast<std::uint32_t>(error.code().value());
    if (const auto kind = classifyWindowsUwfError(raw, request)) return *kind;
  }
  if (dynamic_cast<const wmi::WmiTransportError*>(&error) || error.hasCode(Code::ProviderFailure) || error.hasCode(Code::ProviderNotFound) ||
      error.hasCode(Code::ProviderLoadFailure) || error.hasCode(Code::InvalidNamespace) || error.hasCode(Code::NotAvailable) ||
      error.hasCode(Code::RpcServerFault) || error.hasCode(Code::TimedOut) || error.hasCode(Code::ProviderTimedOut))
    return ErrorKind::Unavailable;
  return ErrorKind::Failed;
}

class Execution {
 public:
  Execution(ClassQueries queries, const Context& context, WmiCurrentIdentities& current) : queries(queries), context(context), current(current) {}

  template <class Invoke>
  void write(Invoke&& invoke) {
    if (context.stop.stop_requested()) throw wmi::WmiCancelled("UWF operation canceled before provider dispatch");
    effect = Effect::Uncertain;
    try {
      std::forward<Invoke>(invoke)();
    } catch (const wmi::WmiException& error) {
      effect = dynamic_cast<const wmi::WmiProviderError*>(&error) ? Effect::Uncertain : effectOf(error.writeEffect());
      throw;
    }
    effect = Effect::Confirmed;
  }

  void invoke(const WmiRow& target, const std::string& method, const WmiRow& inputs = {}) {
    write([&] { queries.operations.invokeMethod(pathOf(target), method, inputs); });
  }

  ClassQueries queries;
  const Context& context;
  WmiCurrentIdentities& current;
  Effect effect = Effect::None;
  ReadCompletion readCompletion = ReadCompletion::NotDispatched;
};

void setBoolean(Execution& execution, const SetBoolean& request) {
  const auto& mapping = propertyMapping(request.property, booleanProperties);
  const auto& binding = mapping.binding;
  const auto targetSession = request.property == BooleanProperty::HormEnabled ? Session::Current : Session::Next;
  if (request.property == BooleanProperty::PersistDomainSecretKey || request.property == BooleanProperty::PersistTscal) {
    const WmiRow properties{{"CurrentSession", WmiValue::fromBool(false)}, {binding.fieldName(targetSession), WmiValue::fromBool(request.value)}};
    execution.write([&] { execution.queries.operations.putInstance(std::string(binding.className), properties, wmi::WmiPutMode::UpdateOnly); });
    return;
  }
  const auto target = readInstance(execution.queries, binding.className, binding.instanceSession(targetSession));
  if (request.property == BooleanProperty::HormEnabled)
    execution.invoke(target, request.value ? "EnableHORM" : "DisableHORM");
  else
    execution.invoke(target, std::string(request.value ? mapping.enableMethod : mapping.disableMethod));
}

void setNumber(Execution& execution, const SetNumber& request) {
  const auto& mapping = propertyMapping(request.property, numberProperties);
  const auto target = readInstance(execution.queries, mapping.binding.className, mapping.binding.instanceSession(Session::Next));
  execution.invoke(target, std::string(mapping.setter), {{std::string(mapping.parameter), WmiValue::fromUInt(request.value)}});
}

void addVolume(Execution& execution, const AddVolume& request) {
  const auto id = normalizeVolumeId(request.volume);
  const std::string name = "Volume{" + id + '}';
  // DriveLetter is part of the UWF_Volume compound [key] with no MOF default;
  // passing an explicit empty string prevents WMI from synthesizing a GUID key
  // that volume creation rejects.
  WmiRow properties{{"CurrentSession", WmiValue::fromBool(false)},
                    {"DriveLetter", WmiValue::fromString(toUpperAscii(request.driveLetter))},
                    {"VolumeName", WmiValue::fromString(name)},
                    {"Protected", WmiValue::fromBool(false)},
                    {"BindByDriveLetter", WmiValue::fromBool(false)}};
  execution.write([&] { execution.queries.operations.putInstance(std::string(volumeClass), properties, wmi::WmiPutMode::CreateOnly); });
}

void setVolume(Execution& execution, const SetVolume& request) {
  const auto target = requireVolume(execution.queries, request.volume, Session::Next);
  if (request.property == VolumeProperty::Protected)
    execution.invoke(target.row, request.value ? "Protect" : "Unprotect");
  else
    execution.invoke(target.row, "SetBindByDriveLetter", {{"bBindByDriveLetter", WmiValue::fromBool(request.value)}});
}

void editExclusion(Execution& execution, const WmiRow& target, const WmiRow& inputs, const ExclusionAction action) {
  const bool add = action == ExclusionAction::Add;
  execution.invoke(target, add ? "AddExclusion" : "RemoveExclusion", inputs);
}

template <class R>
typename R::Result run(Execution& execution, const R& request) {
  auto& operations = execution.queries.operations;
  if constexpr (std::is_same_v<R, GetBoolean>)
    return readBoolean(execution.queries, request);
  else if constexpr (std::is_same_v<R, SetBoolean>) {
    setBoolean(execution, request);
    return {};
  } else if constexpr (std::is_same_v<R, GetNumber>)
    return readNumber(execution.queries, request);
  else if constexpr (std::is_same_v<R, SetNumber>) {
    setNumber(execution, request);
    return {};
  } else if constexpr (std::is_same_v<R, GetOverlayUsage>) {
    const auto row = readInstance(execution.queries, overlayClass);
    return {wmi::row::requireUInt(row, "OverlayConsumption"), wmi::row::requireUInt(row, "AvailableSpace")};
  } else if constexpr (std::is_same_v<R, GetVolumes>) {
    return readVolumes(execution.queries, request.session, &execution.current);
  } else if constexpr (std::is_same_v<R, GetVolume>) {
    const auto target = requireVolume(execution.queries, request.volume, request.session, &execution.current);
    return decodeVolume(target.row, target.id, "get UWF_Volume");
  } else if constexpr (std::is_same_v<R, AddVolume>) {
    addVolume(execution, request);
    return {};
  } else if constexpr (std::is_same_v<R, SetVolume>) {
    setVolume(execution, request);
    return {};
  } else if constexpr (std::is_same_v<R, GetVolumeProperty>) {
    const auto target = requireVolume(execution.queries, request.volume, request.session, &execution.current);
    const auto field = request.property == VolumeProperty::Protected ? "Protected" : "BindByDriveLetter";
    return wmi::row::requireBool(target.row, field);
  } else if constexpr (std::is_same_v<R, GetFileExclusions>)
    return exclusions(operations, requireVolume(execution.queries, request.volume, request.session, &execution.current).row, false);
  else if constexpr (std::is_same_v<R, EditFileExclusion>) {
    const auto target = requireVolume(execution.queries, request.volume, Session::Next);
    editExclusion(execution, target.row, {{"FileName", WmiValue::fromString(request.path)}}, request.action);
    return {};
  } else if constexpr (std::is_same_v<R, FindFileExclusion> || std::is_same_v<R, FindRegistryExclusion>) {
    throw std::logic_error("Exclusion lookup must use the backend's scoped-list derivation");
  } else if constexpr (std::is_same_v<R, GetRegistryExclusions>)
    return exclusions(operations, readInstance(execution.queries, registryClass, request.session), true);
  else if constexpr (std::is_same_v<R, EditRegistryExclusion>) {
    editExclusion(execution, readInstance(execution.queries, registryClass, Session::Next), registryInputs(request.key), request.action);
    return {};
  } else if constexpr (std::is_same_v<R, CommitFile> || std::is_same_v<R, CommitFileDeletion>) {
    const auto target = requireVolume(execution.queries, request.volume, Session::Current, &execution.current);
    if constexpr (std::is_same_v<R, CommitFile>) {
      if (const auto letter = target.row.find("DriveLetter");
          letter != target.row.end() && letter->second.kind() == wmi::WmiValue::Kind::String && letter->second.toString().empty())
        throw compat::Error({ErrorKind::Unsupported, Effect::None, "WMI CommitFile requires a configured Current drive letter", {}});
    }
    execution.invoke(target.row, std::is_same_v<R, CommitFile> ? "CommitFile" : "CommitFileDeletion", {{"FileName", WmiValue::fromString(request.path)}});
    return {};
  } else if constexpr (std::is_same_v<R, CommitRegistry> || std::is_same_v<R, CommitRegistryDeletion>) {
    auto inputs = registryInputs(request.key);
    if (request.valueName) inputs.emplace("ValueName", WmiValue::fromString(*request.valueName));
    execution.invoke(readInstance(execution.queries, registryClass, Session::Current),
                     std::is_same_v<R, CommitRegistry> ? "CommitRegistry" : "CommitRegistryDeletion", inputs);
    return {};
  } else if constexpr (std::is_same_v<R, GetOverlayFiles>) {
    const auto target = readInstance(execution.queries, overlayClass);
    const WmiRow inputs{{"Volume", WmiValue::fromString("Volume{" + normalizeVolumeId(request.volume) + '}')}};
    execution.readCompletion = ReadCompletion::Unknown;
    const auto output = [&] {
      try {
        return operations.callMethodReadOnce(pathOf(target), "GetOverlayFiles", inputs, execution.context.stop);
      } catch (const wmi::WmiException& error) {
        execution.readCompletion = completionOf(error.readCompletion());
        throw;
      }
    }();
    execution.readCompletion = ReadCompletion::ProviderCompleted;
    return wmi::row::readArrayOutput<OverlayFile>(output, "OverlayFiles", [](const WmiRow& row) {
      return OverlayFile{wmi::row::requireEmbeddedString(row, "FileName"), wmi::row::requireEmbeddedUInt64(row, "FileSize")};
    });
  } else if constexpr (std::is_same_v<R, ResetSettings>) {
    execution.invoke(readInstance(execution.queries, filterClass), "ResetSettings");
    return {};
  } else if constexpr (std::is_same_v<R, UpdateWindows>) {
    const auto target = readInstance(execution.queries, servicingClass, Session::Current);
    wmi::WmiMethodOutput output;
    execution.write([&] { output = operations.invokeMethod(pathOf(target), "UpdateWindows"); });
    // Outcome is independent of ReturnValue: the provider can complete the
    // method successfully while its update agent reports failure.
    execution.effect = Effect::Uncertain;
    const auto status = wmi::row::requireUInt(output.values, "UpdateStatus");
    if (status > static_cast<std::uint32_t>(WindowsUpdateOutcome::Failed))
      throw wmi::WmiProtocolError("decode Windows update outcome", "provider returned an unknown UpdateStatus");
    execution.effect = Effect::Confirmed;
    return static_cast<WindowsUpdateOutcome>(status);
  } else if constexpr (std::is_same_v<R, Power>) {
    // Non-administrator WMI power calls can fail to verify shutdown privilege
    // and erroneously report success without shutting down or restarting. Only
    // dispatch WMI when administrator identity is explicitly confirmed; otherwise
    // report Unsupported so FallbackUwf routes the caller to Native.
    if (!execution.context.facts || execution.context.facts->administrator != true) {
      throw wmi::WmiInfrastructureError(static_cast<std::int32_t>(wmi::WmiErrorCode::MethodNotImplemented),
                                        request.action == PowerAction::Shutdown ? "ShutdownSystem" : "RestartSystem",
                                        "WMI power methods require confirmed administrator privileges; route to Native");
    }
    execution.invoke(readInstance(execution.queries, filterClass), request.action == PowerAction::Shutdown ? "ShutdownSystem" : "RestartSystem");
    return {};
  } else {
    // Unsupported variants are rejected by entryPoint before dispatch.
    throw std::logic_error("Request has no WMI entry point");
  }
}

}  // namespace

WmiUwfBackend::WmiUwfBackend(wmi::WmiOperations& operations) : WmiUwfBackend(operations.threadAccessor()) {}

WmiUwfBackend::WmiUwfBackend(Accessor operations) : m_operations(std::move(operations)), m_currentIdentities(std::make_shared<WmiCurrentIdentities>()) {
  if (!m_operations) throw std::invalid_argument("WMI thread accessor is required");
}

std::unique_ptr<compat::UwfTransport> WmiUwfBackend::makeReadView() const {
  std::unique_ptr<WmiUwfBackend> view(new WmiUwfBackend(*this));
  view->m_refreshClasses = std::make_shared<WmiRefreshClasses>();
  return view;
}

std::string WmiUwfBackend::name() const { return std::string(backendName); }

Capability WmiUwfBackend::probeImpl(const Request& request) const {
  const auto entry = entryPoint(request);
  if (!entry.unsupported.empty()) return {Support::Unsupported, entry.unsupported};
  try {
    if (ClassQueries{m_operations(), m_refreshClasses.get()}.status(std::string(entry.className)) == wmi::WmiClassStatus::Missing)
      return {Support::Unsupported, "Required WMI class is absent"};
    // Class discovery provides no method metadata; class presence leaves support unknown.
    return {Support::Unknown, "WMI class is present; member availability is determined by the operation"};
  } catch (const wmi::WmiException& error) {
    if (error.hasCode(wmi::WmiErrorCode::InvalidNamespace) || error.hasCode(wmi::WmiErrorCode::InvalidClass)) return {Support::Unsupported, error.what()};
    return {Support::Unavailable, error.what()};
  } catch (const std::exception& error) {
    return {Support::Unavailable, error.what()};
  } catch (...) {
    return {Support::Unavailable, "WMI capability discovery failed"};
  }
}

Response WmiUwfBackend::dispatch(const Request& request, const Context& context) const {
  const auto entry = entryPoint(request);
  if (!entry.unsupported.empty()) return Response::fail(ErrorKind::Unsupported, entry.unsupported);
  Effect observedEffect = Effect::None;
  ReadCompletion observedCompletion = ReadCompletion::NotDispatched;
  try {
    Execution execution({m_operations(), m_refreshClasses.get(), context.stop}, context, *m_currentIdentities);
    try {
      return std::visit(
          [&](const auto& value) {
            auto result = run(execution, value);
            return Response::success(std::move(result), execution.effect);
          },
          request);
    } catch (...) {
      observedEffect = execution.effect;
      observedCompletion = execution.readCompletion;
      throw;
    }
  } catch (const compat::Error& error) {
    auto failure = error.failure();
    failure.effect = combineEffects(observedEffect, failure.effect);
    failure.readCompletion = observedCompletion;
    return Response::fail(std::move(failure));
  } catch (const wmi::WmiException& error) {
    const auto native = error.diagnostic();
    const auto effect = effectOf(error.writeEffect()) == Effect::Uncertain ? Effect::Uncertain : observedEffect;
    return Response::fail(
        errorKind(error, request), error.what(), effect,
        {{std::string(backendName), error.operation(), native.result ? static_cast<std::int64_t>(native.result) : native.code, error.detail()}},
        observedCompletion);
  } catch (const std::invalid_argument& error) {
    return Response::fail(ErrorKind::InvalidArgument, error.what(), observedEffect, {}, observedCompletion);
  } catch (const std::exception& error) {
    return Response::fail(ErrorKind::Failed, error.what(), observedEffect, {{std::string(backendName), operationName(request), 0, error.what()}},
                          observedCompletion);
  } catch (...) {
    const std::string message = "WMI operation failed with an unknown exception";
    return Response::fail(ErrorKind::Failed, message, observedEffect, {{std::string(backendName), operationName(request), 0, message}}, observedCompletion);
  }
}

}  // namespace uwf::windows::backends
