// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
// clang-format off
#include <Windows.h>
#include <OleAuto.h>
#include <objbase.h>
// clang-format on

#include <QScopeGuard>
#include <QTest>
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "application/commit/CommitWorkflow.h"
#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/operations/contracts/OperationError.h"
#include "application/overlay/HormEligibility.h"
#include "application/staging/execution/FileStagingCommitter.h"
#include "application/uwf/UwfRequestPrecheck.h"
#include "application/uwf/UwfStateRefresh.h"
#include "application/uwf/adapters/UwfApplicationStateSource.h"
#include "application/uwf/adapters/UwfMaintenanceRepositoryFactory.h"
#include "application/uwf/adapters/UwfOverlayMaintenance.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "composition/uwf/SystemUwf.h"
#include "domain/uwf/solvers/UwfFailureSolver.h"
#include "infrastructure/uwf/routing/FallbackUwf.h"
#include "infrastructure/uwf/windows/csp/CspUwfBackend.h"
#include "infrastructure/uwf/windows/native/NativeUwfAbi.h"
#include "infrastructure/uwf/windows/native/NativeUwfBackend.h"
#include "infrastructure/uwf/windows/wmi/WmiUwfBackend.h"
#include "infrastructure/windows/management/csp/WapProvisioningXml.h"
#include "infrastructure/windows/management/wmi/WmiError.h"
#include "infrastructure/windows/management/wmi/WmiException.h"
#include "infrastructure/windows/storage/WindowsVolumeRepository.h"
#include "infrastructure/windows/text/UnicodeConversion.h"
#include "simulation/uwf/FakeUwfBackend.h"
#include "support/windows/RecordingWmiOperations.h"
#include "support/windows/WmiUwfTestFixture.h"

namespace {
using namespace uwf;
constexpr auto memoryVolume = "11111111-2222-3333-4444-555555555555";
class RecordingCsp final : public windows::csp::DmCspTransport {
 public:
  std::vector<QString> requests;
  windows::csp::DmCspReply reply;
  windows::csp::DmCspReply process(const QString& xml, const QStringList&) override {
    requests.push_back(xml);
    return reply;
  }
};

class MemoryCommitSource final : public app::CommitTraversalSource {
 public:
  app::CommitTargetKind kind = app::CommitTargetKind::File;
  bool present = true;
  bool unexpectedChild = false;
  mutable int inspections = 0;
  mutable int verifications = 0;
  std::optional<app::CommitNode> inspect(const app::CommitNode& target) const override {
    ++inspections;
    if (!present) return std::nullopt;
    auto node = target;
    node.kind = kind;
    return node;
  }
  bool exists(const app::CommitNode&) const override {
    ++verifications;
    return present;
  }
  std::string driveLetterForPath(const QString&) const override { return "C:"; }
  app::FileCommitTarget resolveFileTarget(const QString& path) const override { return {memoryVolume, path.mid(2)}; }
  QString enumerateChildren(const app::CommitNode& target, std::stop_token, const app::CommitNodeVisitor& visitor) const override {
    if (unexpectedChild) visitor({kind, target.path + QStringLiteral("\\new"), {}, {}});
    return {};
  }
};
windows::wmi::WmiRow commitProviderRow(bool registry, const std::string& driveLetter = "C:") {
  using Value = windows::wmi::WmiValue;
  if (registry)
    return {{"__PATH", Value::fromString("registry")},
            {"CurrentSession", Value::fromBool(true)},
            {"PersistDomainSecretKey", Value::fromBool(false)},
            {"PersistTSCAL", Value::fromBool(false)}};
  return {{"__PATH", Value::fromString("volume")},
          {"CurrentSession", Value::fromBool(true)},
          {"DriveLetter", Value::fromString(driveLetter)},
          {"VolumeName", Value::fromString("Volume{" + std::string(memoryVolume) + '}')},
          {"BindByDriveLetter", Value::fromBool(true)},
          {"CommitPending", Value::fromBool(false)},
          {"Protected", Value::fromBool(true)}};
}

class MemoryWmiOperations final : public uwf::windows::wmi::WmiOperations {
 public:
  struct Invocation {
    std::string path;
    std::string method;
    windows::wmi::WmiRow inputs;
  };
  bool currentEnabled = false;
  bool volumeConfigured = false;
  bool wmiMaintenanceAvailable = true;
  std::string driveLetter = "C:";
  std::shared_ptr<MemoryCommitSource> commitSource = std::make_shared<MemoryCommitSource>();
  mutable bool nextEnabled = false;
  mutable int writes = 0;
  mutable std::vector<Invocation> invocations;
  mutable std::vector<Invocation> nativeInvocations;
  mutable std::vector<std::string> classProbes;
  mutable std::vector<std::string> queries;
  bool omitVolumeFromEnumeration = false;
  std::function<void()> invocationObserver;
  std::function<void()> queryObserver;
  compat::UwfStateEnvironment environment() const {
    return {
        .isAdministrator = [] { return true; },
        .hiberFileExists = [] { return true; },
        .systemVolumeId = [] { return std::string(memoryVolume); },
    };
  }
  void ensureConnected() const override {}
  std::vector<uwf::windows::wmi::WmiRow> query(const std::string& query, std::stop_token = {}) const override {
    if (query == "SELECT DeviceID, FileSystem, VolumeName, Size, FreeSpace, DriveType FROM Win32_LogicalDisk WHERE DriveType = 2 OR DriveType = 3" ||
        query == "SELECT DeviceID, DriveLetter FROM Win32_Volume")
      return {};
    if (query == "SELECT * FROM UWF_Volume") {
      if (queryObserver) queryObserver();
      queries.push_back(query);
      return volumeConfigured && !omitVolumeFromEnumeration ? std::vector{commitProviderRow(false, driveLetter)} : std::vector<windows::wmi::WmiRow>{};
    }
    throw std::logic_error("unexpected inventory query: " + query);
  }
  std::vector<uwf::windows::wmi::WmiRow> queryInstances(const std::string& query, std::stop_token = {}) const override {
    if (queryObserver) queryObserver();
    queries.push_back(query);
    if (query == "SELECT * FROM UWF_Filter") return {filterRow()};
    if (query == "SELECT * FROM UWF_Volume")
      return volumeConfigured && !omitVolumeFromEnumeration ? std::vector{commitProviderRow(false, driveLetter)} : std::vector<windows::wmi::WmiRow>{};
    if (query == "SELECT * FROM UWF_RegistryFilter") return {commitProviderRow(true)};
    throw std::logic_error("unexpected instance query: " + query);
  }
  uwf::windows::wmi::WmiClassStatus classStatus(const std::string& name) const override {
    classProbes.push_back(name);
    if (!wmiMaintenanceAvailable && (name == "UWF_Volume" || name == "UWF_RegistryFilter")) return windows::wmi::WmiClassStatus::Missing;
    return name == "UWF_Filter" || name == "UWF_Volume" || name == "UWF_RegistryFilter" ? windows::wmi::WmiClassStatus::Present
                                                                                        : windows::wmi::WmiClassStatus::Missing;
  }
  uwf::windows::wmi::WmiRow getObject(const std::string& path) const override {
    const bool currentVolume = path.starts_with("UWF_Volume.CurrentSession=TRUE,");
    if (currentVolume || path.starts_with("UWF_Volume.CurrentSession=FALSE,")) {
      if (!volumeConfigured) throw windows::wmi::WmiInfrastructureError(static_cast<std::int32_t>(windows::wmi::WmiErrorCode::NotFound), "exact volume lookup");
      auto row = commitProviderRow(false, driveLetter);
      row.at("CurrentSession") = windows::wmi::WmiValue::fromBool(currentVolume);
      return row;
    }
    if (path == "filter") return filterRow();
    if (path == "volume" && volumeConfigured) return commitProviderRow(false, driveLetter);
    if (path == "registry") return commitProviderRow(true);
    throw std::logic_error("unexpected object read: " + path);
  }
  std::optional<uwf::windows::wmi::WmiRow> findObject(const std::string& path) const override {
    const bool currentVolume = path.starts_with("UWF_Volume.CurrentSession=TRUE,");
    if (currentVolume || path.starts_with("UWF_Volume.CurrentSession=FALSE,")) {
      if (!volumeConfigured) return std::nullopt;
      auto row = commitProviderRow(false, driveLetter);
      row.at("CurrentSession") = windows::wmi::WmiValue::fromBool(currentVolume);
      return row;
    }
    if (path == "filter") return filterRow();
    if (path == "volume") return volumeConfigured ? std::optional{commitProviderRow(false, driveLetter)} : std::nullopt;
    if (path == "registry") return commitProviderRow(true);
    throw std::logic_error("unexpected object read: " + path);
  }
  uwf::windows::wmi::WmiMethodOutput invokeMethod(const std::string& path, const std::string& method, const uwf::windows::wmi::WmiRow& inputs) const override {
    if (path == "filter" && (method == "Enable" || method == "Disable"))
      nextEnabled = method == "Enable";
    else if (!(path == "volume" && volumeConfigured && (method == "CommitFile" || method == "CommitFileDeletion")) &&
             !(path == "registry" && (method == "CommitRegistry" || method == "CommitRegistryDeletion")))
      throw std::logic_error("unexpected write: " + path + "::" + method);
    invocations.push_back({path, method, inputs});
    ++writes;
    if (invocationObserver) invocationObserver();
    return {};
  }
  uwf::windows::wmi::WmiMethodOutput callMethodRead(const std::string& path, const std::string& method, const uwf::windows::wmi::WmiRow&) const override {
    if (method != "GetExclusions" || (path != "volume" && path != "registry")) throw std::logic_error("unexpected method read: " + path + "::" + method);
    windows::wmi::WmiMethodOutput result;
    result.arrays[path == "registry" ? "ExcludedKeys" : "ExcludedFiles"] = {};
    return result;
  }
  void putInstance(const std::string&, const uwf::windows::wmi::WmiRow&, uwf::windows::wmi::WmiPutMode) const override {
    throw std::logic_error("unexpected instance write");
  }

 private:
  uwf::windows::wmi::WmiRow filterRow() const {
    return {{"__PATH", uwf::windows::wmi::WmiValue::fromString("filter")},
            {"CurrentEnabled", uwf::windows::wmi::WmiValue::fromBool(currentEnabled)},
            {"HORMEnabled", uwf::windows::wmi::WmiValue::fromBool(false)},
            {"NextEnabled", uwf::windows::wmi::WmiValue::fromBool(nextEnabled)}};
  }
};

// Exercise NativeUwfBackend through injected C ABI exports with matching allocators.
// Native and WMI fixtures share data, not execution paths.
thread_local MemoryWmiOperations* activeNativeTransport = nullptr;
struct NativeFixtureLease {
  explicit NativeFixtureLease(MemoryWmiOperations& transport) : prior(std::exchange(activeNativeTransport, &transport)) {}
  ~NativeFixtureLease() { activeNativeTransport = prior; }
  MemoryWmiOperations* prior;
};
HRESULT __cdecl nativeFilter(const bool current, bool* value) {
  *value = current ? activeNativeTransport->currentEnabled : activeNativeTransport->nextEnabled;
  return S_OK;
}
HRESULT __cdecl nativeHorm(bool* value) {
  *value = false;
  return S_OK;
}
HRESULT __cdecl nativeFlags(bool, ULONG* value) {
  *value = 0;
  return S_OK;
}
HRESULT __cdecl nativeExists(bool, const wchar_t*) { return activeNativeTransport->volumeConfigured ? S_OK : HRESULT_FROM_WIN32(ERROR_NOT_FOUND); }
HRESULT __cdecl nativeProtected(bool, const wchar_t*, bool* value) {
  if (!activeNativeTransport->volumeConfigured) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  *value = true;
  return S_OK;
}
HRESULT __cdecl nativeFileExclusions(bool, const wchar_t*, windows::backends::native::StringArray*) {
  return activeNativeTransport->volumeConfigured ? S_OK : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}
HRESULT __cdecl nativeBound(bool, const wchar_t*, bool* value) {
  *value = true;
  return S_OK;
}
void __cdecl nativeRelease(void* value) { HeapFree(GetProcessHeap(), 0, value); }
HRESULT __cdecl nativeVolumes(bool, windows::backends::native::StringArray* output) {
  if (!activeNativeTransport->volumeConfigured) return S_OK;
  output->items = static_cast<BSTR*>(HeapAlloc(GetProcessHeap(), 0, sizeof(BSTR)));
  if (!output->items) return E_OUTOFMEMORY;
  output->capacity = 1;
  const auto id = windows::utf8ToWide(memoryVolume);
  output->items[0] = SysAllocStringLen(id.data(), static_cast<UINT>(id.size()));
  if (!output->items[0]) return E_OUTOFMEMORY;
  output->count = 1;
  return S_OK;
}
HRESULT __cdecl nativeDrive(bool, const wchar_t*, wchar_t** output) {
  const auto drive = windows::utf8ToWide(activeNativeTransport->driveLetter);
  *output = static_cast<wchar_t*>(HeapAlloc(GetProcessHeap(), 0, (drive.size() + 1) * sizeof(wchar_t)));
  if (!*output) return E_OUTOFMEMORY;
  std::copy(drive.c_str(), drive.c_str() + drive.size() + 1, *output);
  return S_OK;
}
HRESULT recordNative(const std::string& method, const std::string& path, windows::wmi::WmiRow inputs) {
  auto& transport = *activeNativeTransport;
  transport.nativeInvocations.push_back({path, method, std::move(inputs)});
  if (transport.invocationObserver) transport.invocationObserver();
  return S_OK;
}
HRESULT __cdecl nativeRemoveVolume(const wchar_t* volume) { return recordNative("RemoveVolume", windows::wideToUtf8(volume), {}); }
HRESULT __cdecl nativeCommitFile(const wchar_t*, const wchar_t* path) {
  return recordNative("CommitFile", "volume", {{"FileName", windows::wmi::WmiValue::fromString(windows::wideToUtf8(path))}});
}
HRESULT __cdecl nativeDeleteFile(const wchar_t*, const wchar_t* path) {
  return recordNative("CommitFileDeletion", "volume", {{"FileName", windows::wmi::WmiValue::fromString(windows::wideToUtf8(path))}});
}
HRESULT __cdecl nativeDeleteRegistry(const bool hasValue, const wchar_t* key, const wchar_t* value) {
  windows::wmi::WmiRow inputs{{"RegistryKey", windows::wmi::WmiValue::fromString(windows::wideToUtf8(key))}};
  if (hasValue) inputs["ValueName"] = windows::wmi::WmiValue::fromString(windows::wideToUtf8(value));
  return recordNative("CommitRegistryDeletion", "registry", std::move(inputs));
}
std::shared_ptr<compat::Backend> nativeFixture(MemoryWmiOperations& transport) {
  using namespace windows::backends;
  const auto lease = std::make_shared<NativeFixtureLease>(transport);
  NativeUwfBindings bindings;
  bindings.supportsTscalObservation = true;
  bindings.resolveExport = [lease](const std::string_view symbol) -> NativeUwfProcedure {
    (void)lease;
    if (symbol == "UwfCfgGetFilterEnabled") return reinterpret_cast<NativeUwfProcedure>(nativeFilter);
    if (symbol == "UwfCfgGetHormEnabled") return reinterpret_cast<NativeUwfProcedure>(nativeHorm);
    if (symbol == "UwfCfgGetOverlayFlags") return reinterpret_cast<NativeUwfProcedure>(nativeFlags);
    if (symbol == "UwfCfgGetVolumes") return reinterpret_cast<NativeUwfProcedure>(nativeVolumes);
    if (symbol == "UwfCfgGetDriveLetter") return reinterpret_cast<NativeUwfProcedure>(nativeDrive);
    if (symbol == "UwfCfgGetVolumeProtected") return reinterpret_cast<NativeUwfProcedure>(nativeProtected);
    if (symbol == "UwfCfgGetFileExclusions") return reinterpret_cast<NativeUwfProcedure>(nativeFileExclusions);
    if (symbol == "UwfCfgGetVolumeBindByDriveLetter") return reinterpret_cast<NativeUwfProcedure>(nativeBound);
    if (symbol == "UwfCfgDoesVolumeExist") return reinterpret_cast<NativeUwfProcedure>(nativeExists);
    if (symbol == "UwfCfgRemoveVolume") return reinterpret_cast<NativeUwfProcedure>(nativeRemoveVolume);
    if (symbol == "UwfCfgCommitFile") return reinterpret_cast<NativeUwfProcedure>(nativeCommitFile);
    if (symbol == "UwfCfgCommitFileDeletion") return reinterpret_cast<NativeUwfProcedure>(nativeDeleteFile);
    if (symbol == "UwfCfgCommitRegistryDeletion") return reinterpret_cast<NativeUwfProcedure>(nativeDeleteRegistry);
    return nullptr;
  };
  bindings.resolveImport = [lease](const std::string_view symbol) -> NativeUwfProcedure {
    (void)lease;
    return symbol == "free" || symbol == "??_V@YAXPEAX@Z" ? reinterpret_cast<NativeUwfProcedure>(nativeRelease) : nullptr;
  };
  return std::make_shared<NativeUwfBackend>(std::move(bindings));
}

compat::UwfStateFacts memoryState(const MemoryWmiOperations& transport, const bool flagsObserved = true) {
  using namespace compat;
  UwfStateFacts state;
  state.administrator = true;
  state.systemVolumeId = memoryVolume;
  state.current.filterEnabled = transport.currentEnabled;
  state.next.filterEnabled = transport.nextEnabled;
  state.current.overlayFlags = flagsObserved ? ObservedBitFacts::known(0) : ObservedBitFacts::unknown();
  state.runtime.horm = false;
  state.runtime.controlDevicePresent = true;
  state.runtime.currentControlSet = 1;
  state.current.registryExclusions = std::vector<std::string>{};
  state.current.volumes.emplace();
  if (transport.volumeConfigured) {
    auto& volume = state.current.volumes.upsert(memoryVolume);
    volume.protectedVolume = true;
    volume.bindByDriveLetter = true;
    volume.driveLetter = transport.driveLetter;
    volume.fileExclusions = std::vector<std::string>{};
  }
  state.targets[memoryVolume].physicalDriveLetters =
      transport.driveLetter.empty() ? std::vector<std::string>{} : std::vector<std::string>{transport.driveLetter};
  return state;
}

std::shared_ptr<app::UwfMaintenanceRepository> maintenanceRepository(MemoryWmiOperations& transport) {
  const auto wmi = std::make_shared<windows::backends::WmiUwfBackend>(transport);
  auto system =
      std::make_shared<app::PrecheckedUwf>(std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{wmi, nativeFixture(transport)}));
  system->updateState(memoryState(transport));
  return app::uwfMaintenanceRepository(system);
}

class MutablePhysicalVolumes final : public app::VolumeRepository {
 public:
  std::vector<core::VolumeInfo> volumes;
  mutable int reads = 0;
  std::vector<core::VolumeInfo> read(std::stop_token) const override {
    ++reads;
    return volumes;
  }
  std::string driveForPath(const std::string&) const override { return {}; }
  std::vector<std::string> mountedPaths(const std::string&) const override { return {}; }
  std::vector<std::string> mountedLetters(const std::string&) const override { return {}; }
  std::string systemDrive() const override { return "C:"; }
};

class NativeUwfCompositionTests final : public QObject {
  Q_OBJECT
  enum class CommitEntry { PrepareFile, PrepareRegistry, RegistryWrite, CommitFile, DeleteFile, CommitRegistry, DeleteRegistry };
  Q_ENUM(CommitEntry)
 private slots:
  void refreshKeepsTheStateTransactionOnTheCallerAndOnlyEntersMtaForWmi() {
    using namespace compat;
    MemoryWmiOperations provider;
    DWORD callerThread = 0, synchronizedThread = 0, hostObservationThread = 0;
    bool callerIsSta = false, providerUsesMta = true;
    provider.queryObserver = [&] {
      APTTYPE apartment{};
      APTTYPEQUALIFIER qualifier{};
      providerUsesMta &= GetCurrentThreadId() != callerThread && SUCCEEDED(CoGetApartmentType(&apartment, &qualifier)) && apartment == APTTYPE_MTA;
    };
    std::jthread caller([&] {
      callerThread = GetCurrentThreadId();
      if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return;
      const auto release = qScopeGuard([] { CoUninitialize(); });
      auto environment = provider.environment();
      environment.hiberFileExists = [&] {
        hostObservationThread = GetCurrentThreadId();
        return false;
      };
      const auto system = test::windows::wmiUwf(provider, std::move(environment));
      system->synchronize([&] {
        synchronizedThread = GetCurrentThreadId();
        (void)system->refreshState();
      });
      APTTYPE apartment{};
      APTTYPEQUALIFIER qualifier{};
      callerIsSta = SUCCEEDED(CoGetApartmentType(&apartment, &qualifier)) && (apartment == APTTYPE_STA || apartment == APTTYPE_MAINSTA);
    });
    caller.join();
    QVERIFY(callerIsSta);
    QCOMPARE(synchronizedThread, callerThread);
    QCOMPARE(hostObservationThread, callerThread);
    QVERIFY(providerUsesMta);
    QCOMPARE(std::ranges::count(provider.queries, std::string{"SELECT * FROM UWF_Filter"}), std::ptrdiff_t{1});
  }
  void routedRefreshSharesFilterRowsOnlyAmongItsOwnReads() {
    using namespace compat;
    MemoryWmiOperations provider;
    const auto router = std::make_shared<FallbackUwf>(std::vector<std::shared_ptr<Backend>>{
        std::make_shared<windows::backends::WmiUwfBackend>(provider), std::make_shared<simulation::FakeUwfBackend>()});
    auto environment = provider.environment();
    std::optional<bool> independentRead;
    environment.hiberFileExists = [&] {
      // The provider phase has already read Current and Next. An ordinary read on the same thread must see a later change.
      provider.currentEnabled = true;
      independentRead = call(*router, GetBoolean{BooleanProperty::FilterEnabled, Session::Current});
      return true;
    };
    const auto system = composition::uwfWithStateRefresh(router, environment);
    const auto refreshed = system->refreshState();
    QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");
    QCOMPARE(system->stateSnapshot()->current.filterEnabled, std::optional{false});
    QCOMPARE(independentRead, std::optional{true});
    QCOMPARE(std::ranges::count(provider.classProbes, std::string{"UWF_Filter"}), std::ptrdiff_t{2});
    QCOMPARE(std::ranges::count(provider.queries, std::string{"SELECT * FROM UWF_Filter"}), std::ptrdiff_t{2});
  }
  void unsupportedWmiSwapfileDoesNotRegisterTheVolume() {
    using namespace compat;
    test::native::RecordingWmiOperations provider;
    app::PrecheckedUwf system(std::make_shared<windows::backends::WmiUwfBackend>(provider));
    UwfStateFacts initial;
    initial.current.filterEnabled = false;
    initial.administrator = true;
    initial.next.volumes.emplace();
    initial.targets[memoryVolume].volumeEligibility = VolumeAdmission{true, true};
    system.updateState(std::move(initial));
    const auto response = system.execute(CreateSwapfile{memoryVolume, "D:", true});
    QVERIFY(response.failure);
    QCOMPARE(response.failure->kind, ErrorKind::Unsupported);
    QCOMPARE(response.effect, Effect::None);
    QVERIFY(provider.invocations.empty());
    QCOMPARE(volumePresence(system.stateSnapshot()->next, memoryVolume), std::optional{false});
  }
  void volumeRemovalReachesNativeWithoutDispatchingToCsp() {
    using namespace compat;
    using namespace windows::backends;
    if constexpr (sizeof(void*) != 8) QSKIP("The Native UWF backend requires the verified x64 ABI");
    MemoryWmiOperations wmi;
    const auto csp = std::make_shared<RecordingCsp>();
    const FallbackUwf router({std::make_shared<WmiUwfBackend>(wmi), std::make_shared<CspUwfBackend>(csp), nativeFixture(wmi)});
    const auto result = router.execute(RemoveVolume{memoryVolume});
    QVERIFY2(result.succeeded(), result.failure ? result.failure->message.c_str() : "");
    QCOMPARE(result.effect, Effect::Confirmed);
    QVERIFY(wmi.invocations.empty());
    QVERIFY(csp->requests.empty());
    QCOMPARE(wmi.nativeInvocations.size(), std::size_t{1});
    QCOMPARE(wmi.nativeInvocations.front().method, std::string{"RemoveVolume"});
    QCOMPARE(wmi.nativeInvocations.front().path, std::string{memoryVolume});
  }
  void solverPreservesPublicRejectionsAcrossBackends_data() {
    QTest::addColumn<bool>("solver");
    QTest::newRow("solver-on") << true;
    QTest::newRow("solver-off") << false;
  }
  void solverPreservesPublicRejectionsAcrossBackends() {
    using namespace compat;
    using namespace windows::backends;
    QFETCH(bool, solver);
    const auto verify = [&](const std::shared_ptr<UwfTransport>& transport) {
      app::PrecheckedUwf system(transport, solver ? &compat::inferUwfRequestFailure : nullptr);
      UwfStateFacts facts;
      facts.current.filterEnabled = true;
      facts.current.volumes.emplace();
      facts.next.volumes.emplace();
      facts.runtime.controlDevicePresent = false;
      facts.runtime.shutdownPrivilegeAvailable = true;
      system.updateState(facts);
      const auto rejected = [&](const Request& request, ErrorKind expected) {
        const auto result = system.execute(request);
        QVERIFY(result.failure);
        QCOMPARE(result.failure->kind, expected);
        QCOMPARE(result.failure->effect, Effect::None);
        QCOMPARE(result.effect, Effect::None);
        QCOMPARE(result.failure->readCompletion, ReadCompletion::NotDispatched);
        QVERIFY(result.attempts.empty());
      };
      rejected(GetOverlayFiles{memoryVolume}, ErrorKind::NotFound);
      rejected(Power{PowerAction::Restart}, ErrorKind::Unavailable);
      facts.current.filterEnabled = false;
      facts.administrator = true;
      facts.runtime.horm = false;
      facts.targets[memoryVolume].volumeEligibility = VolumeAdmission{true, false};
      system.updateState(facts);
      rejected(CreateSwapfile{memoryVolume}, ErrorKind::Conflict);
      rejected(SetVolume{memoryVolume, VolumeProperty::Protected, true}, ErrorKind::Conflict);
      QVERIFY(knownProtectScope(system.stateSnapshot()->runtime) == nullptr);
      const auto observation = call(system, GetAllUnprotected{});
      QCOMPARE(observation.value, std::optional{true});
    };
    class NoCspCalls final : public windows::csp::DmCspTransport {
     public:
      windows::csp::DmCspReply process(const QString&, const QStringList&) override { throw std::logic_error("Unexpected CSP dispatch"); }
    };
    test::native::RecordingWmiOperations wmi;
    const auto fake = std::make_shared<simulation::FakeUwfBackend>();
    verify(std::make_shared<NativeUwfBackend>(NativeUwfBindings{}));
    verify(std::make_shared<WmiUwfBackend>(wmi));
    verify(std::make_shared<CspUwfBackend>(std::make_shared<NoCspCalls>()));
    verify(fake);
    QVERIFY(wmi.invocations.empty());
    QVERIFY(fake->primitiveRequests().empty());
  }
  void missingVolumeReadAcrossBackends_data() {
    QTest::addColumn<bool>("solver");
    QTest::addColumn<bool>("absenceKnown");
    QTest::addColumn<bool>("current");
    for (const bool current : {true, false}) {
      const auto session = current ? "current" : "next";
      QTest::addRow("%s-solver-on-known-absent", session) << true << true << current;
      QTest::addRow("%s-solver-off-known-absent", session) << false << true << current;
      QTest::addRow("%s-solver-on-unobserved", session) << true << false << current;
      QTest::addRow("%s-solver-off-unobserved", session) << false << false << current;
    }
  }
  void missingVolumeReadAcrossBackends() {
    using namespace compat;
    using namespace windows::backends;
    QFETCH(bool, solver);
    QFETCH(bool, absenceKnown);
    QFETCH(bool, current);
    const auto session = current ? Session::Current : Session::Next;
    const std::array<Request, 2> reads{GetVolumeProperty{memoryVolume, VolumeProperty::Protected, session}, GetFileExclusions{memoryVolume, session}};
    const std::size_t expectedAttempts = absenceKnown ? 0 : 1;
    const auto verify = [&](const std::shared_ptr<Backend>& backend) {
      const auto router = std::make_shared<FallbackUwf>(std::vector{backend});
      UwfStateFacts facts;
      auto& selected = current ? facts.current : facts.next;
      auto& other = current ? facts.next : facts.current;
      if (absenceKnown) selected.volumes.emplace();
      other.volumes.emplace();
      for (const auto& request : reads) {
        app::PrecheckedUwf system(router, solver ? &compat::inferUwfRequestFailure : nullptr);
        system.updateState(facts);
        const auto result = system.execute(request);
        QVERIFY(result.failure);
        QVERIFY2(result.failure->kind == ErrorKind::NotFound, result.failure->message.c_str());
        QCOMPARE(result.effect, Effect::None);
        QCOMPARE(result.attempts.size(), expectedAttempts);
      }
    };
    MemoryWmiOperations wmi;
    verify(std::make_shared<WmiUwfBackend>(wmi));
    QCOMPARE(wmi.queries.size(), reads.size() * expectedAttempts);
    const auto csp = std::make_shared<RecordingCsp>();
    csp->reply.hresult = static_cast<std::uint32_t>(HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
    verify(std::make_shared<CspUwfBackend>(csp));
    QCOMPARE(csp->requests.size(), reads.size() * expectedAttempts);
    if constexpr (sizeof(void*) == 8) verify(nativeFixture(wmi));
    const auto fake = std::make_shared<simulation::FakeUwfBackend>();
    verify(fake);
    QCOMPARE(fake->primitiveRequests().size(), reads.size() * expectedAttempts);
  }
  void allVolumeWritesPublishTheSameReceiptsAcrossBackends_data() {
    QTest::addColumn<bool>("protect");
    QTest::addColumn<bool>("solver");
    QTest::newRow("protect-with-solver") << true << true;
    QTest::newRow("protect-without-solver") << true << false;
    QTest::newRow("unprotect-with-solver") << false << true;
    QTest::newRow("unprotect-without-solver") << false << false;
  }
  void allVolumeWritesPublishTheSameReceiptsAcrossBackends() {
    using namespace compat;
    using namespace windows::backends;
    QFETCH(bool, protect);
    QFETCH(bool, solver);
    const std::vector<std::string> ids{memoryVolume, "66666666-7777-8888-9999-aaaaaaaaaaaa"};
    simulation::FakeUwfBackend::State model;
    for (const auto& id : ids) model.next.volumes[id].volume = {id, {}, !protect, false, {}};
    const auto fake = std::make_shared<simulation::FakeUwfBackend>(std::move(model));
    UwfStateFacts initial;
    QVERIFY(app::readUwfState(*fake, initial, {}).succeeded());
    fake->clearPrimitiveRequests();
    initial.administrator = true;
    initial.runtime.protectScope = ids;
    const auto verify = [&](const Uwf& system) {
      system.updateState(initial);
      const Request change = protect ? Request{ProtectAll{}} : Request{UnprotectAll{}};
      const auto response = system.execute(change);
      QVERIFY2(response.succeeded(), response.failure ? response.failure->message.c_str() : "");
      QCOMPARE(response.effect, Effect::Confirmed);
      const auto& receipt = std::get<AllVolumeProtectionResult>(response.value);
      QCOMPARE(receipt.items.size(), ids.size());
      for (std::size_t index = 0; index < ids.size(); ++index) {
        const auto& item = receipt.items[index];
        QCOMPARE(item.volume, ids[index]);
        QCOMPARE(item.before, std::optional{!protect});
        QCOMPARE(item.confirmedProtection, std::optional{protect});
        QCOMPARE(item.effect, Effect::Confirmed);
        QCOMPARE(system.stateSnapshot()->next.volumes.find(ids[index])->protectedVolume, std::optional{protect});
      }
      QCOMPARE(call(system, GetAllProtected{}).value, std::optional{protect});
      QCOMPARE(call(system, GetAllUnprotected{}).value, std::optional{!protect});
      QCOMPARE(system.execute(change).effect, Effect::None);
    };

    static std::vector<std::pair<std::wstring, bool>> nativeWrites;
    nativeWrites.clear();
    NativeUwfBindings bindings;
    bindings.resolveExport = [](std::string_view name) -> NativeUwfProcedure {
      if (name != "UwfCfgSetVolumeProtected") return nullptr;
      const auto setter = +[](const wchar_t* volume, bool value) -> HRESULT {
        nativeWrites.emplace_back(volume, value);
        return S_OK;
      };
      return reinterpret_cast<NativeUwfProcedure>(setter);
    };
    verify(app::PrecheckedUwf(std::make_shared<NativeUwfBackend>(std::move(bindings)), solver ? &compat::inferUwfRequestFailure : nullptr));
    QCOMPARE(nativeWrites.size(), ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
      QCOMPARE(nativeWrites[i].first, std::wstring(ids[i].begin(), ids[i].end()));
      QCOMPARE(nativeWrites[i].second, protect);
    }

    using windows::wmi::WmiValue;
    test::native::RecordingWmiOperations provider;
    for (const auto& id : ids)
      provider.queryResults.push_back(
          {{{"__PATH", WmiValue::fromString(id)}, {"CurrentSession", WmiValue::fromBool(false)}, {"VolumeName", WmiValue::fromString(id)}}});
    verify(app::PrecheckedUwf(std::make_shared<WmiUwfBackend>(provider), solver ? &compat::inferUwfRequestFailure : nullptr));
    const auto verb = protect ? QStringLiteral("Protect") : QStringLiteral("Unprotect");
    QCOMPARE(provider.invocations, (std::vector<QString>{verb, verb}));
    QCOMPARE(provider.invocationPaths, (std::vector<QString>{QString::fromStdString(ids[0]), QString::fromStdString(ids[1])}));

    const auto transport = std::make_shared<RecordingCsp>();
    verify(app::PrecheckedUwf(std::make_shared<CspUwfBackend>(transport), solver ? &compat::inferUwfRequestFailure : nullptr));
    QCOMPARE(transport->requests.size(), ids.size());
    for (std::size_t i = 0; i < ids.size(); ++i) {
      const auto document = windows::csp::decodeWapDocument(transport->requests[i]);
      const auto& target = windows::csp::wapCharacteristic(
          document, {QStringLiteral("UnifiedWriteFilter"), QStringLiteral("NextSession"), QStringLiteral("Volume"), QString::fromStdString(ids[i])});
      QCOMPARE(windows::csp::wapParameter(target, QStringLiteral("Protected")).text, protect ? QStringLiteral("-1") : QStringLiteral("0"));
    }
    verify(app::PrecheckedUwf(fake, solver ? &compat::inferUwfRequestFailure : nullptr));
    QCOMPARE(fake->primitiveRequests().size(), ids.size());
  }
  void cancellationDuringStartupInventoryStopsBeforeFallbackAndUwfRefresh() {
    std::stop_source stop;
    int queries = 0;
    bool usedFallback = false;
    test::native::RecordingWmiOperations disks;
    disks.queryObserver = [&](std::stop_token queryStop) {
      QCOMPARE(queryStop, stop.get_token());
      ++queries;
      stop.request_stop();
      throw windows::wmi::WmiCancelled("enumerate WMI query");
    };
    const auto physical = windows::windowsVolumeRepository(disks, [&](std::stop_token) {
      usedFallback = true;
      return std::vector<core::VolumeInfo>{};
    });
    const auto fake = std::make_shared<simulation::FakeUwfBackend>();
    try {
      (void)composition::uwfWithStateRefresh(fake, {}, physical, {stop.get_token()});
      QFAIL("Startup must propagate cancellation");
    } catch (const compat::Error& error) {
      QCOMPARE(error.failure().kind, compat::ErrorKind::Canceled);
    }
    QCOMPARE(queries, 1);
    QVERIFY(!usedFallback);
    QVERIFY(fake->primitiveRequests().empty());
  }
  void failedCoreHostObservationsInvalidatePreviouslyKnownFacts() {
    const auto fake = std::make_shared<simulation::FakeUwfBackend>();
    compat::UwfStateEnvironment environment;
    bool failed = false;
    environment.isAdministrator = [&] {
      if (failed) throw std::runtime_error("Cannot query administrator token");
      return true;
    };
    environment.systemVolumeId = [&] { return failed ? "invalid" : memoryVolume; };
    const auto system = composition::uwfWithStateRefresh(fake, environment);
    QVERIFY(system->refreshState().succeeded());
    QVERIFY(system->state().administrator.has_value());
    QVERIFY(system->state().systemVolumeId.has_value());
    failed = true;
    QVERIFY(system->refreshState().failure);
    const auto state = system->state();
    // Atomic refresh discards the incomplete candidate and records refreshFailure
    // onto the last complete baseline so writes remain blocked until recovery.
    QVERIFY(state.refreshFailure);
    QCOMPARE(state.administrator, std::optional<bool>{true});
    QCOMPARE(state.systemVolumeId, std::optional<std::string>{memoryVolume});
    const auto blocked = system->execute(compat::SetBoolean{compat::BooleanProperty::FilterEnabled, true});
    QVERIFY(blocked.failure);
    QCOMPARE(blocked.effect, compat::Effect::None);
    failed = false;
    QVERIFY(system->refreshState().succeeded());
    QVERIFY(!system->state().refreshFailure);
  }
  void initialRefreshMatchesConfiguredAliasesFromTheSameInventory_data() {
    QTest::addColumn<bool>("reverse");
    QTest::addColumn<bool>("configuredMounted");
    QTest::addColumn<bool>("initializeFactory");
    for (const bool reverse : {false, true})
      for (const bool configuredMounted : {false, true})
        for (const bool initializeFactory : {false, true})
          QTest::newRow(qPrintable(QStringLiteral("reverse-%1/configured-mounted-%2/factory-%3").arg(reverse).arg(configuredMounted).arg(initializeFactory)))
              << reverse << configuredMounted << initializeFactory;
  }
  void initialRefreshMatchesConfiguredAliasesFromTheSameInventory() {
    QFETCH(bool, reverse);
    QFETCH(bool, configuredMounted);
    QFETCH(bool, initializeFactory);
    using namespace compat;
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.current.volumes.emplace(memoryVolume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{
                                                      .volume = {memoryVolume, configuredMounted ? "F:" : "G:", true, false, false}, .fileExclusions = {}});
    initial.next = initial.current;
    initial.next.volumes.at(memoryVolume).volume.driveLetter = "E:";
    initial.runtime.host.fileMaintenancePrefixes[memoryVolume] = "F:";
    const auto native = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    native->seedFile(memoryVolume, "\\Item", "before");
    native->writeFile(memoryVolume, "\\Item", "after");
    // The production router has no published configuration before its first
    // refresh. Do not seed the global state from the native fixture here.
    const auto router = std::make_shared<FallbackUwf>(std::vector<std::shared_ptr<Backend>>{native});
    const auto physical = std::make_shared<MutablePhysicalVolumes>();
    physical->volumes = {{.driveLetter = "E:", .volumeName = memoryVolume, .fileSystem = "NTFS", .label = {}, .physical = {true, true}},
                         {.driveLetter = "F:", .volumeName = memoryVolume, .fileSystem = "NTFS", .label = {}, .physical = {true, true}}};
    if (reverse) std::ranges::reverse(physical->volumes);
    compat::UwfStateEnvironment environment;
    environment.isAdministrator = [] { return true; };
    const auto system = composition::uwfWithStateRefresh(router, environment, initializeFactory ? physical : nullptr);
    if (!initializeFactory) {
      const auto source = app::uwfApplicationStateSource(system, physical, true);
      const auto observed = source->readOperation()({});
      QVERIFY(observed.snapshot.uwfAvailable);
    }
    QCOMPARE(physical->reads, 1);
    const auto published = system->state();
    QVERIFY(!published.refreshFailure);
    QCOMPARE(std::ranges::count(native->primitiveRequests(), Request{GetBoolean{BooleanProperty::FilterEnabled, Session::Current}}), std::ptrdiff_t{1});
    QCOMPARE(published.current.volumes.find(memoryVolume)->driveLetter, std::optional<std::string>{configuredMounted ? "F:" : "G:"});
    QCOMPARE(compat::resolvedPhysicalDriveLetter(published, memoryVolume, published.next.volumes.find(memoryVolume)->driveLetter),
             std::optional<std::string>{"E:"});
    if (configuredMounted)
      QCOMPARE(compat::resolvedPhysicalDriveLetter(published, memoryVolume, published.current.volumes.find(memoryVolume)->driveLetter),
               std::optional<std::string>{"F:"});
    native->clearTrace();
    native->clearPrimitiveRequests();
    const auto receipt = system->execute(CommitFile{memoryVolume, "\\Item"});
    QCOMPARE(receipt.succeeded(), configuredMounted);
    QCOMPARE(physical->reads, 1);  // Dispatch consumes the published identity.
    if (configuredMounted) {
      QCOMPARE(receipt.effect, Effect::Confirmed);
      QCOMPARE(native->primitiveRequests(), (std::vector<Request>{CommitFile{memoryVolume, "\\Item"}}));
      QCOMPARE(native->readFile(memoryVolume, "\\Item"), std::optional<std::string>{"after"});
    } else {
      QVERIFY(receipt.failure);
      QCOMPARE(receipt.failure->kind, ErrorKind::Conflict);
      QCOMPARE(receipt.effect, Effect::None);
      QVERIFY(native->primitiveRequests().empty());
    }
  }
  void globalRefreshReplacesProtectionScopeAndAdmissionWithThePhysicalInventory_data() {
    QTest::addColumn<bool>("currentFilter");
    QTest::newRow("inactive") << false;
    QTest::newRow("active") << true;
  }
  void globalRefreshReplacesProtectionScopeAndAdmissionWithThePhysicalInventory() {
    QFETCH(bool, currentFilter);
    constexpr auto added = "22222222-2222-2222-2222-222222222222";
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = currentFilter;
    initial.current.volumes.emplace(
        memoryVolume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {memoryVolume, "C:", false, false, false}, .fileExclusions = {}});
    initial.next = initial.current;
    const auto raw = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto physical = std::make_shared<MutablePhysicalVolumes>();
    physical->volumes = {{.driveLetter = "C:", .volumeName = memoryVolume, .fileSystem = "NTFS", .label = {}, .physical = {true, true}}};
    compat::UwfStateEnvironment environment;
    environment.isAdministrator = [] { return true; };
    int inventories = 0;
    bool fail = false;
    bool eligible = true;
    environment.volumeProtectionInventory = [&](bool active, const compat::Context&) {
      if (active != currentFilter) throw std::logic_error("Protection inventory used the wrong Current filter state");
      ++inventories;
      if (fail) throw std::runtime_error("Protection inventory unavailable");
      compat::VolumeProtectionInventory inventory;
      for (const auto& volume : physical->volumes) {
        const auto id = *compat::parseVolumeId(volume.volumeName);
        inventory.recordAdmission(id, compat::VolumeAdmission{true, eligible});
      }
      return inventory;
    };
    const auto system = composition::uwfWithStateRefresh(raw, environment);
    const auto source = app::uwfApplicationStateSource(system, physical, true);
    const auto refresh = source->readOperation();
    QCOMPARE(refresh({}).volumes.size(), std::size_t{1});
    QCOMPARE(compat::knownProtectScope(system->stateSnapshot()->runtime)->size(), std::size_t{1});
    auto configuration = raw->snapshot();
    configuration.current.volumes.emplace(
        added, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {added, "D:", false, false, false}, .fileExclusions = {}});
    configuration.next = configuration.current;
    raw->seed(configuration);
    physical->volumes.push_back({.driveLetter = "D:", .volumeName = added, .fileSystem = "NTFS", .label = {}, .physical = {true, true}});
    QCOMPARE(refresh({}).volumes.size(), std::size_t{2});
    QCOMPARE(inventories, 2);
    QCOMPARE(physical->reads, 2);
    const auto updated = system->state();
    QCOMPARE(compat::knownProtectScope(updated.runtime)->size(), std::size_t{2});
    QVERIFY(updated.targets.at(added).volumeEligibility->protectionEligible);
    const auto response = system->execute(compat::ProtectAll{});
    QVERIFY2(!response.failure, response.failure ? response.failure->message.c_str() : "");
    const auto& applied = std::get<compat::AllVolumeProtectionResult>(response.value);
    QCOMPARE(applied.items.size(), std::size_t{2});
    QVERIFY(raw->snapshot().next.volumes.at(added).volume.protectedVolume);
    QCOMPARE(inventories, 2);  // The operation consumes state without rediscovery.
    eligible = false;
    (void)refresh({});
    QVERIFY(compat::knownProtectScope(system->stateSnapshot()->runtime)->empty());
    QVERIFY(!system->state().targets.at(added).volumeEligibility->protectionEligible);
    fail = true;
    QVERIFY(refresh({}).snapshot.uwfAvailable);
    QVERIFY(!system->state().refreshFailure);
    QVERIFY(compat::knownProtectScope(system->stateSnapshot()->runtime) == nullptr);
    QVERIFY(!system->state().targets.at(added).volumeEligibility.has_value());
    QVERIFY(system->execute(compat::ProtectAll{}).failure);
    fail = false;
    eligible = true;
    physical->volumes.erase(physical->volumes.begin() + 1);
    (void)refresh({});
    QCOMPARE(compat::knownProtectScope(system->stateSnapshot()->runtime)->size(), std::size_t{1});
    QVERIFY(!system->state().targets.at(added).volumeEligibility.has_value());
    QCOMPARE(compat::resolvedPhysicalDriveLetter(system->state(), added), std::optional<std::string>{""});
    QVERIFY(!system->state().refreshFailure);
  }
  void registeredSystemPartitionRemainsInScopeWhenItsRegistrationAdmissionIsUnknown() {
    using namespace compat;
    simulation::FakeUwfBackend::State initial;
    initial.next.volumes.emplace(
        memoryVolume, simulation::FakeUwfBackend::VolumeConfiguration{.volume = {memoryVolume, "", false, false, false}, .fileExclusions = {}});
    const auto fake = std::make_shared<simulation::FakeUwfBackend>(initial);
    compat::UwfStateEnvironment environment;
    environment.isAdministrator = [] { return true; };
    environment.volumeProtectionInventory = [](bool, const Context&) {
      compat::VolumeProtectionInventory inventory;
      inventory.recordAdmission(memoryVolume, Failure{ErrorKind::AccessDenied, Effect::None, "Registration admission unavailable", {}}, true);
      return inventory;
    };
    const auto system = composition::uwfWithStateRefresh(fake, environment);
    const auto refreshed = system->refreshState();
    QVERIFY(refreshed.succeeded());
    QVERIFY(!refreshed.warnings.empty());
    const auto snapshot = system->stateSnapshot();
    const auto* scope = compat::knownProtectScope(snapshot->runtime);
    QVERIFY(scope != nullptr);
    QCOMPARE(*scope, (std::vector<std::string>{memoryVolume}));
    const auto protectedAll = system->execute(ProtectAll{});
    QVERIFY2(protectedAll.succeeded(), protectedAll.failure ? protectedAll.failure->message.c_str() : "");
    QVERIFY(fake->snapshot().next.volumes.at(memoryVolume).volume.protectedVolume);
  }
  void partialProtectionInventoryAllowsOnlyConfirmedSingleVolumeRegistrations() {
    using namespace compat;
    constexpr auto unreadable = "22222222-2222-2222-2222-222222222222";
    const auto fake = std::make_shared<simulation::FakeUwfBackend>();
    compat::UwfStateEnvironment environment;
    environment.isAdministrator = [] { return true; };
    environment.volumeProtectionInventory = [&](bool, const Context&) {
      compat::VolumeProtectionInventory inventory;
      inventory.recordAdmission(unreadable, Failure{ErrorKind::AccessDenied, Effect::None, "Cannot read physical volume", {}});
      inventory.recordAdmission(memoryVolume, VolumeAdmission{true, true});
      return inventory;
    };
    const auto system = composition::uwfWithStateRefresh(fake, environment);
    const auto refreshed = system->refreshState();
    QVERIFY(refreshed.succeeded());
    QVERIFY(std::ranges::any_of(refreshed.warnings, [&](const auto& warning) {
      return warning.find(unreadable) != std::string::npos && warning.find("Cannot read physical volume") != std::string::npos;
    }));
    const auto batch = system->execute(ProtectAll{});
    QVERIFY(batch.failure);
    QCOMPARE(batch.failure->kind, ErrorKind::Unavailable);
    QCOMPARE(batch.effect, Effect::None);
    const auto unknown = system->execute(SetVolume{unreadable, VolumeProperty::Protected, true});
    QVERIFY(unknown.failure);
    QCOMPARE(unknown.failure->kind, ErrorKind::Unavailable);
    const auto single = system->execute(SetVolume{memoryVolume, VolumeProperty::Protected, true});
    QVERIFY2(single.succeeded(), single.failure ? single.failure->message.c_str() : "");
    QVERIFY(fake->snapshot().next.volumes.at(memoryVolume).volume.protectedVolume);
    QVERIFY(!fake->snapshot().next.volumes.contains(unreadable));
  }
  void explicitRefreshInvalidatesFailedCapabilityFactsAndPreservesTheCoreBarrier() {
    MemoryWmiOperations transport;
    transport.currentEnabled = true;
    auto environment = transport.environment();
    int romReads = 0, servicingReads = 0, hibernationReads = 0;
    int failureMode = 0;
    environment.hiberFileExists = [&] {
      ++hibernationReads;
      if (failureMode) throw std::runtime_error("Hibernation observation failed");
      return true;
    };
    environment.romDisposition = [&](const compat::Context&) {
      ++romReads;
      return failureMode ? compat::Response::fail(failureMode == 2 ? compat::ErrorKind::NotFound : compat::ErrorKind::AccessDenied, "ROM observation failed")
                         : compat::Response::success(std::uint32_t{3});
    };
    environment.hormVolumeProtection = [&](const compat::Context&) {
      return failureMode ? compat::Response::fail(compat::ErrorKind::Unavailable, "HORM observation failed") : compat::Response::success(true);
    };
    environment.capturedSettingsAvailable = [&](const compat::Context&) {
      return failureMode ? compat::Response::fail(compat::ErrorKind::Unavailable, "Defaults observation failed") : compat::Response::success(true);
    };
    environment.shutdownPrivilegeAvailable = [&](const compat::Context&) {
      return failureMode ? compat::Response::fail(compat::ErrorKind::Unavailable, "Privilege observation failed") : compat::Response::success(false);
    };
    environment.servicingAdmission = [&](const compat::Context&) -> compat::ServicingAdmissionResult {
      ++servicingReads;
      if (failureMode) return compat::Failure{compat::ErrorKind::Unavailable, compat::Effect::None, "Servicing observation failed", {}};
      return compat::ServicingAdmissionFacts{compat::servicingStatus::started, true};
    };
    simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.next.filterEnabled = true;
    const auto fake = std::make_shared<simulation::FakeUwfBackend>(std::move(initial));
    const auto system = composition::uwfWithStateRefresh(fake, environment);
    QVERIFY(system->refreshState().succeeded());
    QCOMPARE(romReads, 1);
    QCOMPARE(servicingReads, 1);
    QCOMPARE(hibernationReads, 1);
    auto facts = system->state();
    QVERIFY(!facts.refreshFailure);
    QCOMPARE(facts.runtime.romDisposition.valueBits, std::uint32_t{3});
    QCOMPARE(facts.runtime.controlDevicePresent, std::optional<bool>{true});
    QCOMPARE(facts.runtime.hiberFile, std::optional<bool>{true});
    QCOMPARE(facts.runtime.hormVolumesProtected, std::optional<bool>{true});
    QCOMPARE(facts.capturedSettingsAvailable, std::optional<bool>{true});
    QCOMPARE(facts.runtime.shutdownPrivilegeAvailable, std::optional<bool>{false});
    QCOMPARE(facts.runtime.servicingStatus, std::optional<std::uint32_t>{compat::servicingStatus::started});
    QCOMPARE(facts.runtime.savedServicingFilter, compat::SavedFilterState::Enabled);
    failureMode = 1;
    const auto partial = system->refreshState();
    QVERIFY(partial.succeeded());
    facts = system->state();
    QVERIFY(!facts.refreshFailure);
    QVERIFY(!facts.runtime.controlDevicePresent.has_value());
    QCOMPARE(facts.runtime.romDisposition.knownMask, std::uint32_t{0});
    QVERIFY(std::ranges::any_of(partial.warnings, [](const auto& message) { return message.find("ROM observation failed") != std::string::npos; }));
    QVERIFY(!facts.runtime.hiberFile.has_value());
    QVERIFY(!facts.runtime.hormVolumesProtected.has_value());
    QVERIFY(!facts.capturedSettingsAvailable.has_value());
    QVERIFY(!facts.runtime.shutdownPrivilegeAvailable.has_value());
    QVERIFY(!facts.runtime.servicingStatus.has_value());
    QCOMPARE(facts.runtime.savedServicingFilter, compat::SavedFilterState::Unknown);
    failureMode = 2;
    QVERIFY(system->refreshState().succeeded());
    QCOMPARE(system->state().runtime.controlDevicePresent, std::optional<bool>{false});
    QCOMPARE(romReads, 3);
    QCOMPARE(servicingReads, 3);
    QCOMPARE(hibernationReads, 3);
    QVERIFY(transport.invocations.empty());
  }
  void capabilityObservationFailuresDoNotBlockIndependentWrites_data() {
    QTest::addColumn<int>("observation");
    const std::array names{"hibernation-file", "horm-volumes", "captured-defaults", "shutdown-privilege", "servicing", "protection-inventory", "rom-disposition"};
    for (std::size_t index = 0; index < names.size(); ++index) QTest::newRow(names[index]) << static_cast<int>(index);
  }
  void capabilityObservationFailuresDoNotBlockIndependentWrites() {
    QFETCH(int, observation);
    using namespace compat;
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.current.volumes.emplace(
        memoryVolume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {memoryVolume, "C:", true, false, false}, .fileExclusions = {}});
    initial.next = initial.current;
    const auto raw = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    raw->seedFile(memoryVolume, "\\Item", "before");
    raw->writeFile(memoryVolume, "\\Item", "after");
    const auto physical = std::make_shared<MutablePhysicalVolumes>();
    physical->volumes = {{.driveLetter = "C:", .volumeName = memoryVolume, .fileSystem = "NTFS", .label = {}, .physical = {true, true}}};
    bool fail = false;
    const Failure denied{ErrorKind::AccessDenied, Effect::None, "Capability observation denied", {}};
    const auto boolean = [&](const int field) { return fail && observation == field ? Response::fail(denied.kind, denied.message) : Response::success(true); };
    compat::UwfStateEnvironment environment;
    environment.isAdministrator = [] { return true; };
    environment.systemVolumeId = [] { return memoryVolume; };
    environment.romDisposition = [&](const Context&) {
      return fail && observation == 6 ? Response::fail(denied.kind, denied.message) : Response::success(std::uint32_t{0});
    };
    environment.hiberFileExists = [&] {
      if (fail && observation == 0) throw Error(denied);
      return true;
    };
    environment.hormVolumeProtection = [&](const Context&) { return boolean(1); };
    environment.capturedSettingsAvailable = [&](const Context&) { return boolean(2); };
    environment.shutdownPrivilegeAvailable = [&](const Context&) { return boolean(3); };
    environment.servicingAdmission = [&](const Context&) -> ServicingAdmissionResult {
      if (fail && observation == 4) return denied;
      return ServicingAdmissionFacts{servicingStatus::notStarted, {}};
    };
    environment.volumeProtectionInventory = [&](bool, const Context&) {
      if (fail && observation == 5) throw Error(denied);
      return compat::VolumeProtectionInventory{std::vector<std::string>{memoryVolume}, {{memoryVolume, {true, true}}}};
    };
    const auto system = composition::uwfWithStateRefresh(raw, environment);
    const auto source = app::uwfApplicationStateSource(system, physical, true);
    const auto refresh = source->readOperation();
    QVERIFY(refresh({}).snapshot.uwfAvailable);
    fail = true;
    const auto receipt = system->refreshState();
    QVERIFY(receipt.succeeded());
    QCOMPARE(receipt.warnings.size(), std::size_t{1});
    const auto facts = system->state();
    QVERIFY(!facts.refreshFailure);
    QCOMPARE(facts.runtime.hiberFile.has_value(), observation != 0);
    QCOMPARE(facts.runtime.hormVolumesProtected.has_value(), observation != 1);
    QCOMPARE(facts.capturedSettingsAvailable.has_value(), observation != 2);
    QCOMPARE(facts.runtime.shutdownPrivilegeAvailable.has_value(), observation != 3);
    QCOMPARE(facts.runtime.servicingStatus.has_value(), observation != 4);
    QCOMPARE(facts.runtime.savedServicingFilter != compat::SavedFilterState::Unknown, observation != 4);
    QCOMPARE(compat::knownProtectScope(facts.runtime) != nullptr, observation != 5);
    QCOMPARE(facts.targets.at(memoryVolume).volumeEligibility.has_value(), observation != 5);
    QCOMPARE(facts.runtime.romDisposition.knownMask == 0, observation == 6);
    raw->clearPrimitiveRequests();
    QVERIFY(system->execute(SetNumber{NumberProperty::WarningThreshold, 610}).succeeded());
    QVERIFY(system->execute(CommitFile{memoryVolume, "\\Item"}).succeeded());
    QCOMPARE(raw->primitiveRequests(), (std::vector<Request>{SetNumber{NumberProperty::WarningThreshold, 610}, CommitFile{memoryVolume, "\\Item"}}));
    const auto updated = refresh({});
    QVERIFY(updated.snapshot.uwfAvailable);
    QCOMPARE(updated.snapshot.current.overlay.warningThresholdMb, std::uint32_t{610});
    QVERIFY(updated.overlayPolicy.transportAvailable);
    QVERIFY(source->publishedOperation()({}).snapshot.uwfAvailable);
    if (observation == 5) {
      raw->clearPrimitiveRequests();
      QVERIFY(system->execute(ProtectAll{}).failure);
      QVERIFY(raw->primitiveRequests().empty());
      QVERIFY(system->execute(UnprotectAll{}).succeeded());
    }
    if (observation == 6) {
      QVERIFY(!facts.runtime.controlDevicePresent.has_value());
      raw->clearPrimitiveRequests();
      const auto power = system->execute(Power{PowerAction::Restart});
      QVERIFY2(power.succeeded(), power.failure ? power.failure->message.c_str() : "");
      QCOMPARE(raw->primitiveRequests(), (std::vector<Request>{Power{PowerAction::Restart}}));
      QCOMPARE(raw->snapshot().powerRequests, (std::vector<PowerAction>{PowerAction::Restart}));
    }
    fail = false;
    const auto recovered = system->refreshState();
    QVERIFY(recovered.succeeded());
    QVERIFY(recovered.warnings.empty());
    const auto restored = system->state();
    QVERIFY(restored.runtime.hiberFile.has_value());
    QVERIFY(restored.runtime.hormVolumesProtected.has_value());
    QVERIFY(restored.capturedSettingsAvailable.has_value());
    QVERIFY(restored.runtime.shutdownPrivilegeAvailable.has_value());
    QVERIFY(restored.runtime.servicingStatus.has_value());
    QVERIFY(restored.runtime.savedServicingFilter != compat::SavedFilterState::Unknown);
    QVERIFY(compat::knownProtectScope(restored.runtime) != nullptr);
    QVERIFY(restored.targets.at(memoryVolume).volumeEligibility.has_value());
  }
  void maintenanceObservationRefreshesRecoveredHormPrerequisites_data() {
    QTest::addColumn<int>("observation");
    QTest::addColumn<bool>("readFails");
    QTest::addColumn<app::HormIssue>("expectedIssue");
    QTest::newRow("hibernation-file-unreadable-host-reports-absent") << 0 << true << app::HormIssue::HibernationUnavailable;
    QTest::newRow("hibernation-file-absent") << 0 << false << app::HormIssue::HibernationUnavailable;
    QTest::newRow("volume-protection-unreadable") << 1 << true << app::HormIssue::PrerequisitesUnknown;
    QTest::newRow("volume-protection-unmet") << 1 << false << app::HormIssue::VolumesUnprotected;
  }
  void maintenanceObservationRefreshesRecoveredHormPrerequisites() {
    QFETCH(int, observation);
    QFETCH(bool, readFails);
    QFETCH(app::HormIssue, expectedIssue);
    using namespace compat;
    uwf::simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    initial.current.overlayFlags = flags::readOnlyMedia;
    initial.current.volumes.emplace(
        memoryVolume, uwf::simulation::FakeUwfBackend::VolumeConfiguration{.volume = {memoryVolume, "C:", true, false, false}, .fileExclusions = {}});
    initial.next = initial.current;
    const auto raw = std::make_shared<uwf::simulation::FakeUwfBackend>(initial);
    const auto physical = std::make_shared<MutablePhysicalVolumes>();
    physical->volumes = {{.driveLetter = "C:", .volumeName = memoryVolume, .fileSystem = "NTFS", .label = {}, .physical = {true, true}}};
    bool recovered = false;
    int hibernationReads = 0, protectionReads = 0, capabilityReads = 0, detailReads = 0;
    compat::UwfStateEnvironment environment;
    environment.isAdministrator = [] { return true; };
    environment.systemVolumeId = [] { return memoryVolume; };
    environment.romDisposition = [](const Context&) { return Response::success(std::uint32_t{0}); };
    environment.hiberFileExists = [&] {
      ++hibernationReads;
      if (!recovered && observation == 0 && readFails) throw Error({ErrorKind::AccessDenied, Effect::None, "Hibernation fact unavailable", {}});
      return recovered || observation != 0;
    };
    environment.hormVolumeProtection = [&](const Context&) {
      ++protectionReads;
      if (!recovered && observation == 1 && readFails) return Response::fail(ErrorKind::AccessDenied, "Protection fact unavailable");
      return Response::success(recovered || observation != 1);
    };
    const auto system = composition::uwfWithStateRefresh(raw, environment);
    const auto initialRefresh = system->refreshState();
    QVERIFY(initialRefresh.succeeded());
    QVERIFY(!system->state().refreshFailure);
    app::OverlayMaintenanceReadOnlyPorts details{.hormVolumeProtection =
                                                     [&](std::stop_token) {
                                                       ++detailReads;
                                                       return app::OverlayHormVolumeProtection{recovered || observation != 1, {}, {}};
                                                     },
                                                 .hibernationCapabilities =
                                                     [&](std::stop_token) {
                                                       ++capabilityReads;
                                                       return app::OverlayHibernationCapabilities{true, recovered || observation != 0,
                                                                                                  app::HibernationFileType::Full};
                                                     }};
    const auto maintenance = app::uwfOverlayMaintenance(system, physical, std::move(details));
    const auto before = maintenance->observe();
    const auto prerequisite = observation == 0 ? before.horm.hibernationAvailable : before.horm.allVolumesProtected;
    QCOMPARE(prerequisite, expectedIssue == app::HormIssue::PrerequisitesUnknown ? std::nullopt : std::optional{false});
    const auto eligibility = app::evaluateHormEligibility(before, true);
    QVERIFY(!eligibility.allowed());
    QCOMPARE(eligibility.issue, expectedIssue);
    const auto hibernationBefore = hibernationReads, protectionBefore = protectionReads;
    QCOMPARE(physical->reads, 1);
    QCOMPARE(compat::resolvedPhysicalDriveLetter(system->state(), memoryVolume), std::optional<std::string>{"C:"});
    raw->clearTrace();
    recovered = true;
    physical->volumes.front().driveLetter = "D:";
    const auto cached = maintenance->snapshot();
    QVERIFY(cached);
    QCOMPARE(observation == 0 ? cached->horm.hibernationAvailable : cached->horm.allVolumesProtected, prerequisite);
    QCOMPARE(hibernationReads, hibernationBefore);
    QCOMPARE(protectionReads, protectionBefore);
    QCOMPARE(physical->reads, 1);
    QCOMPARE(cached->storage.volumes->front().driveLetter, QStringLiteral("C:"));
    QVERIFY(raw->trace().empty());
    // Reopening the HORM dialog calls this adapter, without a main-window refresh.
    const auto observed = maintenance->observe();
    QCOMPARE(hibernationReads, hibernationBefore + 1);
    QCOMPARE(protectionReads, protectionBefore + 1);
    QCOMPARE(capabilityReads, 2);
    QCOMPARE(detailReads, 2);
    QCOMPARE(physical->reads, 2);
    QCOMPARE(compat::resolvedPhysicalDriveLetter(system->state(), memoryVolume), std::optional<std::string>{"D:"});
    QCOMPARE(system->state().current.volumes.find(memoryVolume)->driveLetter, std::optional<std::string>{"C:"});
    QCOMPARE(observed.storage.volumes->front().driveLetter, QStringLiteral("D:"));
    QCOMPARE(system->state().runtime.hiberFile, std::optional{true});
    QCOMPARE(system->state().runtime.hormVolumesProtected, std::optional{true});
    QCOMPARE(observed.horm.hibernationAvailable, std::optional{true});
    QCOMPARE(observed.horm.allVolumesProtected, std::optional{true});
    QVERIFY(app::evaluateHormEligibility(observed, true).allowed());
    QVERIFY(!system->state().refreshFailure);
    QVERIFY(std::ranges::none_of(raw->trace(), [](const auto& call) { return isWrite(call.request); }));
    QVERIFY(!raw->snapshot().runtime.horm.enabled);
    raw->clearTrace();
    QVERIFY(app::evaluateHormEligibility(*maintenance->snapshot(), true).allowed());
    QCOMPARE(hibernationReads, hibernationBefore + 1);
    QCOMPARE(protectionReads, protectionBefore + 1);
    QCOMPARE(capabilityReads, 2);
    QCOMPARE(detailReads, 2);
    QCOMPARE(physical->reads, 2);
    QVERIFY(raw->trace().empty());
  }
  void maintenanceObservationKeepsTheCoreRefreshFailureBarrier() {
    using namespace compat;
    const auto raw = std::make_shared<uwf::simulation::FakeUwfBackend>();
    int capabilityReads = 0;
    compat::UwfStateEnvironment environment;
    environment.isAdministrator = [] { return true; };
    environment.hiberFileExists = [] { return true; };
    const auto system = composition::uwfWithStateRefresh(raw, environment);
    const auto maintenance = app::uwfOverlayMaintenance(system, {}, {.hibernationCapabilities = [&](std::stop_token) {
                                                          ++capabilityReads;
                                                          return app::OverlayHibernationCapabilities{true, true, app::HibernationFileType::Full};
                                                        }});
    QVERIFY(maintenance->observe().readError.isEmpty());
    QCOMPARE(capabilityReads, 1);
    raw->inject({.request = GetNumber{NumberProperty::CriticalThreshold},
                 .operation = {},
                 .kind = ErrorKind::AccessDenied,
                 .message = "Critical threshold read denied"});
    const auto failed = maintenance->observe();
    QVERIFY(system->state().refreshFailure);
    QVERIFY(failed.readError.contains(QStringLiteral("Critical threshold read denied")));
    QCOMPARE(capabilityReads, 1);
    raw->clearTrace();
    const auto blocked = system->execute(SetNumber{NumberProperty::WarningThreshold, 610});
    QVERIFY(blocked.failure);
    QCOMPARE(blocked.effect, Effect::None);
    QVERIFY(raw->trace().empty());
    QVERIFY(maintenance->snapshot()->readError.contains(QStringLiteral("Critical threshold read denied")));
    QVERIFY(raw->trace().empty());
    QVERIFY(maintenance->observe().readError.isEmpty());
    QVERIFY(!system->state().refreshFailure);
    QCOMPARE(capabilityReads, 2);
    QVERIFY(std::ranges::none_of(raw->trace(), [](const auto& call) { return isWrite(call.request); }));
  }
  void disabledSessionDoesNotQueryInapplicableControlState() {
    MemoryWmiOperations transport;
    auto environment = transport.environment();
    int romReads = 0, hormReads = 0;
    environment.romDisposition = [&](const compat::Context&) {
      ++romReads;
      return compat::Response::fail(compat::ErrorKind::NotFound, "No UwfvolControl");
    };
    environment.hormVolumeProtection = [&](const compat::Context&) {
      ++hormReads;
      return compat::Response::fail(compat::ErrorKind::Unsupported, "No active filters");
    };
    simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = false;
    const auto fake = std::make_shared<simulation::FakeUwfBackend>(std::move(initial));
    const auto system = composition::uwfWithStateRefresh(fake, environment);
    const auto response = system->refreshState();
    QVERIFY(response.succeeded());
    QCOMPARE(romReads, 0);
    QCOMPARE(hormReads, 0);
    QCOMPARE(system->state().runtime.controlDevicePresent, std::optional<bool>{false});
    QCOMPARE(system->state().runtime.romDisposition.knownMask, std::uint32_t{0});
  }
  void explicitRefreshLoadsDriverAdmissionForPhysicalTargets() {
    MemoryWmiOperations transport;
    auto environment = transport.environment();
    int admissions = 0;
    environment.volumeProtectionInventory = [&](const bool active, const compat::Context&) {
      ++admissions;
      if (!active) throw std::logic_error("Incorrect Current filter state");
      return compat::VolumeProtectionInventory{{}, {{memoryVolume, {true, false}}}};
    };
    simulation::FakeUwfBackend::State initial;
    initial.current.filterEnabled = true;
    const auto fake = std::make_shared<simulation::FakeUwfBackend>(std::move(initial));
    const auto system = composition::uwfWithStateRefresh(fake, environment);
    auto facts = system->state();
    facts.targets[memoryVolume] = {};
    system->updateState(std::move(facts));
    QVERIFY(system->refreshState().succeeded());
    QCOMPARE(admissions, 1);
    const auto eligibility = system->state().targets.at(memoryVolume).volumeEligibility;
    QVERIFY(eligibility.has_value());
    QVERIFY(eligibility->fixedMedia);
    QVERIFY(!eligibility->protectionEligible);
  }
  void productionCompositionUsesPublishedTargetFactsWithoutRefreshing_data() {
    QTest::addColumn<bool>("observable");
    QTest::newRow("known-missing") << true;
    QTest::newRow("unavailable-continues") << false;
  }
  void productionCompositionUsesPublishedTargetFactsWithoutRefreshing() {
    QFETCH(bool, observable);
    MemoryWmiOperations transport;
    transport.volumeConfigured = true;
    transport.commitSource->present = false;
    auto environment = transport.environment();
    const auto system = test::windows::wmiUwf(transport, environment);
    auto facts = memoryState(transport);
    const compat::Request request = compat::CommitFile{memoryVolume, "\\missing.txt"};
    if (observable) {
      facts.fileObservation = compat::FileTargetObservation{request, memoryVolume, {14, compat::FileMaintenanceKind::Missing, false}};
    }
    system->updateState(std::move(facts));
    const auto response = system->execute(request);
    const bool rejected = observable;
    QCOMPARE(response.failure.has_value(), rejected);
    if (rejected) {
      QCOMPARE(response.failure->kind, compat::ErrorKind::NotFound);
      QCOMPARE(response.effect, compat::Effect::None);
      QVERIFY(!response.failure->diagnostics.empty());
      QCOMPARE(response.failure->diagnostics.front().backend, std::string{"UwfAdmission"});
    } else {
      QCOMPARE(response.effect, compat::Effect::Confirmed);
      QCOMPARE(transport.invocations.size(), std::size_t{1});
      QCOMPARE(transport.invocations.front().method, std::string{"CommitFile"});
    }
    QCOMPARE(transport.queries.size(), rejected ? std::size_t{0} : std::size_t{1});
    QVERIFY(transport.nativeInvocations.empty());
  }
  void deletionUsesInjectedStateBeforeAndAfterWrites_data() {
    QTest::addColumn<bool>("registry");
    QTest::addColumn<bool>("newContent");
    for (const bool registry : {false, true})
      for (const bool changed : {false, true})
        QTest::newRow(qUtf8Printable(QStringLiteral("registry-%1-new-content-%2").arg(registry).arg(changed))) << registry << changed;
  }
  void deletionUsesInjectedStateBeforeAndAfterWrites() {
    QFETCH(bool, registry);
    QFETCH(bool, newContent);
    MemoryWmiOperations wmi;
    wmi.currentEnabled = wmi.nextEnabled = true;
    wmi.volumeConfigured = true;  // The injected C: system volume protects registry changes as well as files.
    auto source = wmi.commitSource;
    source->kind = registry ? app::CommitTargetKind::RegistryKey : app::CommitTargetKind::Folder;
    wmi.invocationObserver = [source] { source->present = false; };
    bool called = false;
    app::CommitInteraction interaction;
    interaction.run = [&](const app::CommitRequest& request, const std::shared_ptr<app::CommitBackend> backend) {
      called = true;
      const auto plan = backend->prepare(request, {}, {}, {});
      QCOMPARE(plan.progress().failed, 0);
      const auto targets = plan.targets();
      QCOMPARE(targets.size(), 1);
      source->unexpectedChild = newContent;
      const auto result = backend->execute(targets.front(), request.operation);
      QCOMPARE(result.succeeded, !newContent);
      QCOMPARE(wmi.invocations.size(), newContent ? std::size_t{0} : std::size_t{1});
      QVERIFY(wmi.nativeInvocations.empty());
      QCOMPARE(source->verifications, 2);
      if (newContent)
        QVERIFY(!result.failureDetail.isEmpty());
      else {
        QCOMPARE(wmi.invocations.front().path, registry ? std::string{"registry"} : std::string{"volume"});
        QCOMPARE(wmi.invocations.front().method, registry ? std::string{"CommitRegistryDeletion"} : std::string{"CommitFileDeletion"});
      }
    };
    app::CommitWorkflow workflow(maintenanceRepository(wmi), std::move(interaction), source);
    if (registry)
      workflow.commitRegistryDeletionKey(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\VirtualCommitFixture"), std::nullopt);
    else
      workflow.commitFileDeletionPath(QStringLiteral("C:\\VirtualCommitFixture"));
    QVERIFY(called);
  }
  void stagingScanAndCommitUseTheSameInjectedSource() {
    MemoryWmiOperations wmi;
    wmi.currentEnabled = wmi.nextEnabled = true;
    wmi.volumeConfigured = true;
    wmi.wmiMaintenanceAvailable = false;
    auto source = wmi.commitSource;
    app::FileStagingCommitter committer(maintenanceRepository(wmi), source);
    const QString path = QStringLiteral("C:\\VirtualCommitFixture\\file.bin");
    auto stagingPlan = committer.plan({{app::FileStagingKind::File, path}});
    auto operation = committer.revalidate(stagingPlan);
    QCOMPARE(operation.totalFiles(), std::size_t{1});
    QCOMPARE(operation.advance(), path);
    QCOMPARE(source->inspections, 2);
    QCOMPARE(operation.result().committedFiles, std::size_t{1});
    QCOMPARE(wmi.nativeInvocations.size(), std::size_t{1});
    QVERIFY(wmi.invocations.empty());
    QCOMPARE(wmi.nativeInvocations.front().method, std::string{"CommitFile"});
  }
  void typedRegistryDeletionKeepsDefaultValueDistinctFromTheKey_data() {
    QTest::addColumn<bool>("wholeKey");
    QTest::newRow("default-value") << false;
    QTest::newRow("whole-key") << true;
  }
  void typedRegistryDeletionKeepsDefaultValueDistinctFromTheKey() {
    QFETCH(bool, wholeKey);
    MemoryWmiOperations wmi;
    wmi.currentEnabled = wmi.nextEnabled = true;
    wmi.volumeConfigured = true;
    auto source = wmi.commitSource;
    source->kind = wholeKey ? app::CommitTargetKind::RegistryKey : app::CommitTargetKind::RegistryValue;
    wmi.invocationObserver = [source] { source->present = false; };
    bool executed = false;
    app::CommitInteraction interaction;
    interaction.run = [&](const app::CommitRequest& selected, const std::shared_ptr<app::CommitBackend> backend) {
      auto request = selected;
      request.target.kind = source->kind;
      request.target.valueName.clear();
      if (!wholeKey) {
        try {
          (void)backend->prepare(request, {}, {}, {});
          QFAIL("Default-value deletion must fail before preparing a whole-key target");
        } catch (const app::OperationError& error) {
          QCOMPARE(error.failureKind(), app::OperationFailureKind::Unsupported);
          QCOMPARE(error.writeEffect(), app::WriteEffect::None);
        }
        executed = true;
        return;
      }
      const auto prepared = backend->prepare(request, {}, {}, {});
      QCOMPARE(prepared.targets().size(), 1);
      const auto result = backend->execute(prepared.targets().constFirst(), request.operation);
      QVERIFY(result.succeeded);
      executed = true;
    };
    app::CommitWorkflow workflow(maintenanceRepository(wmi), std::move(interaction), source);
    workflow.commitRegistryDeletionKey(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\TypedFixture"), std::optional<QString>{QStringLiteral("SelectedValue")});
    QVERIFY(executed);
    QCOMPARE(wmi.invocations.size(), wholeKey ? std::size_t{1} : std::size_t{0});
    QVERIFY(wmi.nativeInvocations.empty());
    if (wholeKey) {
      QCOMPARE(wmi.invocations.front().method, std::string{"CommitRegistryDeletion"});
      QVERIFY(!wmi.invocations.front().inputs.contains("ValueName"));
    }
  }
  void nativeAdaptersUseAnInjectedTransportWithoutComCalls() {
    MemoryWmiOperations transport;
    const auto system = test::windows::wmiUwf(transport, transport.environment());
    auto initial = system->state();
    initial.administrator = true;
    system->updateState(std::move(initial));
    QVERIFY(!compat::call(*system, compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Next}));
    const auto written = system->execute(compat::SetBoolean{compat::BooleanProperty::FilterEnabled, true});
    // This intentionally incomplete WMI-only transport acknowledges the write,
    // then cannot complete the required global refresh. Keep both facts.
    QVERIFY(written.failure.has_value());
    QCOMPARE(written.effect, compat::Effect::Confirmed);
    QVERIFY(system->state().refreshFailure.has_value());
    QCOMPARE(transport.writes, 1);
    QVERIFY(compat::call(*system, compat::GetBoolean{compat::BooleanProperty::FilterEnabled, compat::Session::Next}));
    const auto inventory = system->execute(compat::GetVolumes{compat::Session::Current});
    QVERIFY2(inventory.succeeded(), inventory.failure ? inventory.failure->message.c_str() : "");
    QVERIFY(std::get<compat::VolumeInventory>(inventory.value).volumes.empty());
    QCOMPARE(inventory.effect, compat::Effect::None);
    QCOMPARE(uwf::app::resolveUwfCapability(*system, true), uwf::app::UwfCapability::Available);
    QVERIFY(uwf::windows::windowsVolumeRepository(transport)->read().empty());
    const auto unavailable = uwf::app::publishedUwfSnapshot(system->state(), uwf::app::UwfCapability::Unavailable, true, {});
    QVERIFY(!unavailable.uwfAvailable);
    QVERIFY(unavailable.elevated);
  }
  void singleWmiUsesAnExistingSharedOverlayObservation_data() {
    QTest::addColumn<CommitEntry>("entry");
    const std::array entries{std::pair{"prepare-file", CommitEntry::PrepareFile},      std::pair{"prepare-registry", CommitEntry::PrepareRegistry},
                             std::pair{"registry-write", CommitEntry::RegistryWrite},  std::pair{"commit-file", CommitEntry::CommitFile},
                             std::pair{"delete-file", CommitEntry::DeleteFile},        std::pair{"commit-registry", CommitEntry::CommitRegistry},
                             std::pair{"delete-registry", CommitEntry::DeleteRegistry}};
    for (const auto& [name, entry] : entries) QTest::newRow(name) << entry;
  }
  void singleWmiUsesAnExistingSharedOverlayObservation() {
    QFETCH(CommitEntry, entry);
    MemoryWmiOperations transport;
    transport.currentEnabled = true;
    transport.volumeConfigured = true;
    const auto system = test::windows::wmiUwf(transport, transport.environment());
    QCOMPARE(system->probe(compat::GetNumber{compat::NumberProperty::OverlayFlags, compat::Session::Current}).support, compat::Support::Unsupported);
    system->updateState(memoryState(transport));  // A previous explicit refresh supplied flags from another capability.
    const auto repository = app::uwfMaintenanceRepository(system);
    const auto registry = repository->prepareRegistryMaintenance();
    bool writing = false;
    switch (entry) {
      case CommitEntry::PrepareFile:
        QCOMPARE(repository->fileCommitRequirement(memoryVolume), app::CommitRequirement::requiresUwfCommit());
        break;
      case CommitEntry::PrepareRegistry:
        QCOMPARE(repository->registryCommitRequirement(), app::CommitRequirement::requiresUwfCommit());
        break;
      case CommitEntry::RegistryWrite:
        QCOMPARE(repository->registryWriteRequirement(), app::CommitRequirement::requiresUwfCommit());
        break;
      case CommitEntry::CommitFile:
        repository->prepareVolumeTargets().front()->commitFile("C:\\Fixture.txt");
        writing = true;
        break;
      case CommitEntry::DeleteFile:
        repository->prepareVolumeTargets().front()->commitFileDeletion("C:\\Fixture.txt");
        writing = true;
        break;
      case CommitEntry::CommitRegistry:
        registry->commit("HKEY_LOCAL_MACHINE\\SOFTWARE\\Fixture", "Setting");
        writing = true;
        break;
      case CommitEntry::DeleteRegistry:
        registry->commitDeletion("HKEY_LOCAL_MACHINE\\SOFTWARE\\Fixture", std::string("Setting"));
        writing = true;
        break;
    }
    QCOMPARE(transport.invocations.size(), writing ? std::size_t{1} : std::size_t{0});
    QCOMPARE(transport.queries.size(), writing ? std::size_t{1} : std::size_t{0});
    for (const auto& query : transport.queries) {
      QVERIFY(query != "SELECT * FROM UWF_Filter");
      QVERIFY(query != "SELECT * FROM UWF_OverlayConfig");
    }
    QVERIFY(transport.nativeInvocations.empty());
  }
  void exactLookupWorksThroughTheMtaCompositionAfterAnOmission_data() {
    QTest::addColumn<bool>("present");
    QTest::newRow("configured-but-omitted") << true;
    QTest::newRow("exact-not-found") << false;
  }
  void exactLookupWorksThroughTheMtaCompositionAfterAnOmission() {
    QFETCH(bool, present);
    MemoryWmiOperations transport;
    transport.volumeConfigured = present;
    transport.omitVolumeFromEnumeration = true;
    const auto system = test::windows::wmiUwf(transport, transport.environment());
    const auto response = system->execute(compat::GetVolumeProperty{memoryVolume, compat::VolumeProperty::Protected, compat::Session::Current});
    QCOMPARE(response.succeeded(), present);
    if (present)
      QVERIFY(std::get<bool>(response.value));
    else {
      QVERIFY(response.failure);
      QCOMPARE(response.failure->kind, compat::ErrorKind::NotFound);
    }
    QCOMPARE(response.effect, compat::Effect::None);
    QVERIFY(transport.invocations.empty());
    QVERIFY(transport.nativeInvocations.empty());
  }
};

}  // namespace

QTEST_APPLESS_MAIN(NativeUwfCompositionTests)
#include "NativeUwfCompositionTests.moc"
