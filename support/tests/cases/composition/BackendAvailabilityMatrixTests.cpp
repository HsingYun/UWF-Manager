// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
// clang-format off
#include <Windows.h>
#include <OleAuto.h>
// clang-format on

#include <QTest>
#include <QUrl>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "application/configuration/commands/UwfmgrCommandParser.h"
#include "application/configuration/contracts/ConfigurationPlan.h"
#include "application/configuration/execution/ConfigurationExecutor.h"
#include "application/configuration/planning/ConfigurationScript.h"
#include "application/configuration/volumes/VolumeConfigurationEditor.h"
#include "application/console/ConsoleCommandExecutor.h"
#include "application/operations/contracts/OperationError.h"
#include "application/overlay/policy/OverlayPolicyConstraints.h"
#include "application/staging/execution/FileStagingCommitter.h"
#include "application/uwf/adapters/UwfApplicationStateSource.h"
#include "application/uwf/adapters/UwfConfigurationRepository.h"
#include "application/uwf/adapters/UwfMaintenanceRepositoryFactory.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "application/volumes/contracts/VolumeRepository.h"
#include "composition/uwf/SystemUwf.h"
#include "domain/uwf/model/OverlayType.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"
#include "infrastructure/uwf/routing/FallbackUwf.h"
#include "infrastructure/uwf/windows/csp/CspUwfBackend.h"
#include "infrastructure/uwf/windows/native/NativeUwfAbi.h"
#include "infrastructure/uwf/windows/native/NativeUwfBackend.h"
#include "infrastructure/uwf/windows/wmi/WmiUwfBackend.h"
#include "infrastructure/windows/management/csp/DmCspTransport.h"
#include "infrastructure/windows/management/wmi/WmiError.h"
#include "infrastructure/windows/management/wmi/WmiException.h"
#include "infrastructure/windows/management/wmi/WmiOperations.h"
#include "infrastructure/windows/text/UnicodeConversion.h"

namespace {
using namespace uwf;
using namespace uwf::compat;
using namespace uwf::windows;
using namespace uwf::windows::backends;
using windows::csp::DmCspAvailability;
using windows::csp::DmCspReply;
using windows::csp::DmCspTransport;
using windows::wmi::WmiClassStatus;
using windows::wmi::WmiErrorCode;
using windows::wmi::WmiInfrastructureError;
using windows::wmi::WmiMethodOutput;
using windows::wmi::WmiOperations;
using windows::wmi::WmiPutMode;
using windows::wmi::WmiRow;
using windows::wmi::WmiTransportError;
using windows::wmi::WmiValue;

constexpr auto kPrimaryVolumeId = "11111111-2222-3333-4444-555555555555";
constexpr auto kPrimaryVolumeName = "Volume{11111111-2222-3333-4444-555555555555}";
constexpr auto kSecondaryVolumeId = "66666666-7777-8888-9999-aaaaaaaaaaaa";
constexpr auto kSecondaryVolumeName = "Volume{66666666-7777-8888-9999-aaaaaaaaaaaa}";
constexpr auto kGuidOnlyVolumeId = "22222222-3333-4444-5555-666666666666";
constexpr auto kSeededFileExclusion = "\\Seeded\\File.log";
constexpr auto kSeededRegistryExclusion = "HKEY_LOCAL_MACHINE\\SOFTWARE\\Seeded";

enum class WmiMode { Available, Absent, Unavailable };
enum class CspMode { Available, AbsentTransport, AbsentClass, UnavailableTransport, UnavailableRpc };
enum class NativeMode { Available, Absent, Unavailable };
enum class SoleBackend { Wmi, Csp, Native };
enum class PeerFailureMode { Absent, Unavailable };

struct MatrixVolume {
  std::string driveLetter;
  bool protectedVolume = true;
  bool bindByDriveLetter = true;
  std::uint32_t swapfileSize = 0;
  std::vector<std::string> fileExclusions;
  bool wmiNullDriveLetter = false;
  bool wmiMissingDriveLetter = false;
  bool nativeMissingProtected = false;
};

struct MatrixSession {
  bool filterEnabled = true;
  bool servicingEnabled = false;
  bool persistDomainSecretKey = true;
  bool persistTscal = false;
  std::uint32_t overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
  std::uint32_t maximumOverlaySize = 2048;
  std::uint32_t overlayFlags = flags::persistent;
  std::uint32_t savedMode = 0;
  std::map<std::string, MatrixVolume> volumes;
  std::vector<std::string> registryExclusions;
};

struct MatrixHost {
  MatrixSession current;
  MatrixSession next;
  bool hormEnabled = false;
  bool shutdownPending = false;
  bool overlayCommit = false;
  std::uint32_t warningThreshold = 1024;
  std::uint32_t criticalThreshold = 1536;
  std::uint32_t resetPersistentState = 0;
  std::uint32_t overlayConsumption = 128;
  std::uint32_t availableSpace = 1920;
  std::uint32_t romDisposition = 0;
  std::set<std::string> wmiEmptyVolumeNameIds;

  mutable std::size_t wmiClassProbes = 0;
  mutable std::vector<std::string> wmiQueries;
  mutable std::vector<std::string> wmiWrites;
  mutable std::vector<QString> cspRequests;
  mutable std::size_t cspSuccessfulReads = 0;
  mutable std::size_t cspSuccessfulWrites = 0;
  mutable std::size_t nativeReadCalls = 0;
  mutable std::vector<std::string> nativeWrites;

  MatrixHost() {
    MatrixVolume primary;
    primary.driveLetter = "C:";
    primary.protectedVolume = true;
    primary.bindByDriveLetter = true;
    primary.fileExclusions = {kSeededFileExclusion};

    current.filterEnabled = true;
    current.persistDomainSecretKey = true;
    current.persistTscal = true;
    current.volumes.emplace(kPrimaryVolumeId, primary);
    current.registryExclusions = {kSeededRegistryExclusion};

    next = current;
    next.persistDomainSecretKey = false;
    next.persistTscal = false;
  }

  MatrixSession& session(const bool isCurrent) { return isCurrent ? current : next; }
  const MatrixSession& session(const bool isCurrent) const { return isCurrent ? current : next; }

  void resetCounters() {
    wmiClassProbes = 0;
    wmiQueries.clear();
    wmiWrites.clear();
    cspRequests.clear();
    cspSuccessfulReads = 0;
    cspSuccessfulWrites = 0;
    nativeReadCalls = 0;
    nativeWrites.clear();
  }

  static void addUnique(std::vector<std::string>& items, const std::string& value) {
    if (std::ranges::find(items, value) == items.end()) items.push_back(value);
  }
  static void removeItem(std::vector<std::string>& items, const std::string& value) { std::erase(items, value); }
};

class MatrixVolumeRepository final : public app::VolumeRepository {
 public:
  std::vector<core::VolumeInfo> volumes;
  MatrixVolumeRepository() {
    core::VolumeInfo primary;
    primary.driveLetter = "C:";
    primary.volumeName = "\\\\?\\" + std::string(kPrimaryVolumeName) + "\\";
    primary.fileSystem = "NTFS";
    primary.physical = {true, true};
    volumes.push_back(std::move(primary));

    core::VolumeInfo secondary;
    secondary.driveLetter = "D:";
    secondary.volumeName = "\\\\?\\" + std::string(kSecondaryVolumeName) + "\\";
    secondary.fileSystem = "NTFS";
    secondary.physical = {true, true};
    volumes.push_back(std::move(secondary));
  }
  std::vector<core::VolumeInfo> read(std::stop_token = {}) const override { return volumes; }
  std::string driveForPath(const std::string&) const override { return "C:"; }
  std::vector<std::string> mountedPaths(const std::string&) const override { return {}; }
  std::vector<std::string> mountedLetters(const std::string&) const override { return {}; }
  std::string systemDrive() const override { return "C:"; }
};

class MatrixWmiOperations final : public WmiOperations {
 public:
  MatrixWmiOperations(std::shared_ptr<MatrixHost> host, const WmiMode mode) : m_host(std::move(host)), m_mode(mode) {}

  void ensureConnected() const override {
    if (m_mode == WmiMode::Unavailable) throwUnavailable("connect WMI");
  }
  std::vector<WmiRow> query(const std::string& wql, std::stop_token = {}) const override { return queryInstances(wql); }
  WmiClassStatus classStatus(const std::string&) const override {
    ++m_host->wmiClassProbes;
    if (m_mode == WmiMode::Absent) return WmiClassStatus::Missing;
    if (m_mode == WmiMode::Unavailable) throwUnavailable("probe WMI class");
    return WmiClassStatus::Present;
  }
  std::vector<WmiRow> queryInstances(const std::string& wql, std::stop_token = {}) const override {
    if (m_mode == WmiMode::Absent) throwAbsent("query " + wql);
    if (m_mode == WmiMode::Unavailable) throwUnavailable("query " + wql);
    m_host->wmiQueries.push_back(wql);
    if (wql == "SELECT * FROM UWF_Filter") return {filterRow()};
    if (wql == "SELECT * FROM UWF_Overlay") return {overlayRow()};
    if (wql == "SELECT * FROM UWF_OverlayConfig") return {overlayConfigRow(true), overlayConfigRow(false)};
    if (wql == "SELECT * FROM UWF_RegistryFilter") return {registryRow(true), registryRow(false)};
    if (wql == "SELECT * FROM UWF_Servicing") return {servicingRow(true), servicingRow(false)};
    if (wql == "SELECT * FROM UWF_Volume") {
      std::vector<WmiRow> rows;
      for (const bool isCurrent : {true, false}) {
        for (const auto& [id, volume] : m_host->session(isCurrent).volumes) {
          auto row = volumeRow(isCurrent, id, volume);
          if (m_host->wmiEmptyVolumeNameIds.contains(id)) row["VolumeName"] = WmiValue::fromString("");
          rows.push_back(std::move(row));
        }
      }
      return rows;
    }
    throw std::logic_error("Unexpected WMI query: " + wql);
  }
  WmiRow getObject(const std::string& path) const override {
    if (m_mode == WmiMode::Absent) throwAbsent("getObject " + path);
    if (m_mode == WmiMode::Unavailable) throwUnavailable("getObject " + path);
    if (auto found = findObject(path)) return *found;
    throw WmiInfrastructureError(static_cast<std::int32_t>(WmiErrorCode::NotFound), "getObject " + path, "WMI instance not found");
  }
  std::optional<WmiRow> findObject(const std::string& path) const override {
    if (m_mode == WmiMode::Absent) throwAbsent("findObject " + path);
    if (m_mode == WmiMode::Unavailable) throwUnavailable("findObject " + path);
    if (path == "filter") return filterRow();
    if (path == "overlay") return overlayRow();
    if (path == "config-current") return overlayConfigRow(true);
    if (path == "config-next") return overlayConfigRow(false);
    if (path == "registry-current") return registryRow(true);
    if (path == "registry-next") return registryRow(false);
    if (path == "servicing-current") return servicingRow(true);
    if (path == "servicing-next") return servicingRow(false);
    if (path.starts_with("vol-current-") || path.starts_with("vol-next-")) {
      const bool isCurrent = path.starts_with("vol-current-");
      const auto id = path.substr(isCurrent ? std::string_view("vol-current-").size() : std::string_view("vol-next-").size());
      const auto& volumes = m_host->session(isCurrent).volumes;
      if (const auto found = volumes.find(id); found != volumes.end()) return volumeRow(isCurrent, id, found->second);
      return std::nullopt;
    }
    if (path.starts_with("UWF_Volume.")) {
      const bool isCurrent = path.find("CurrentSession=TRUE") != std::string::npos;
      const auto pos = path.find("VolumeName=\"");
      if (pos != std::string::npos) {
        const auto start = pos + std::string_view("VolumeName=\"").size();
        const auto end = path.find('"', start);
        if (end != std::string::npos) {
          if (const auto id = parseVolumeId(path.substr(start, end - start))) {
            const auto& volumes = m_host->session(isCurrent).volumes;
            if (const auto found = volumes.find(*id); found != volumes.end()) return volumeRow(isCurrent, *id, found->second);
          }
        }
      }
      return std::nullopt;
    }
    throw std::logic_error("Unexpected WMI object lookup: " + path);
  }
  WmiMethodOutput invokeMethod(const std::string& path, const std::string& method, const WmiRow& inputs = {}) const override {
    if (m_mode == WmiMode::Absent) throwAbsent("invokeMethod " + method);
    if (m_mode == WmiMode::Unavailable) throwUnavailable("invokeMethod " + method);
    m_host->wmiWrites.push_back(path + "::" + method);
    if (path == "filter") {
      if (method == "Enable" || method == "Disable") {
        m_host->next.filterEnabled = (method == "Enable");
        return {};
      }
      if (method == "EnableHORM" || method == "DisableHORM") {
        m_host->hormEnabled = (method == "EnableHORM");
        return {};
      }
      if (method == "ResetSettings" || method == "ShutdownSystem" || method == "RestartSystem") return {};
    } else if (path == "overlay") {
      if (method == "SetWarningThreshold") {
        m_host->warningThreshold = inputs.at("size").toUInt();
        return {};
      }
      if (method == "SetCriticalThreshold") {
        m_host->criticalThreshold = inputs.at("size").toUInt();
        return {};
      }
    } else if (path == "config-next") {
      if (method == "SetType") {
        m_host->next.overlayType = inputs.at("type").toUInt();
        return {};
      }
      if (method == "SetMaximumSize") {
        m_host->next.maximumOverlaySize = inputs.at("size").toUInt();
        return {};
      }
    } else if (path == "servicing-next") {
      if (method == "Enable" || method == "Disable") {
        m_host->next.servicingEnabled = (method == "Enable");
        return {};
      }
    } else if (path == "servicing-current" && method == "UpdateWindows") {
      WmiMethodOutput output;
      output.values["UpdateStatus"] = WmiValue::fromUInt(static_cast<std::uint32_t>(WindowsUpdateOutcome::Completed));
      return output;
    } else if (path.starts_with("vol-next-")) {
      const auto id = path.substr(std::string_view("vol-next-").size());
      auto& volume = m_host->next.volumes.at(id);
      if (method == "Protect" || method == "Unprotect") {
        volume.protectedVolume = (method == "Protect");
        return {};
      }
      if (method == "SetBindByDriveLetter") {
        volume.bindByDriveLetter = inputs.at("bBindByDriveLetter").toBool();
        return {};
      }
      if (method == "AddExclusion") {
        MatrixHost::addUnique(volume.fileExclusions, inputs.at("FileName").toString());
        return {};
      }
      if (method == "RemoveExclusion") {
        MatrixHost::removeItem(volume.fileExclusions, inputs.at("FileName").toString());
        return {};
      }
    } else if (path.starts_with("vol-current-")) {
      if (method == "CommitFile" || method == "CommitFileDeletion") return {};
    } else if (path == "registry-next") {
      if (method == "AddExclusion") {
        MatrixHost::addUnique(m_host->next.registryExclusions, inputs.at("RegistryKey").toString());
        return {};
      }
      if (method == "RemoveExclusion") {
        MatrixHost::removeItem(m_host->next.registryExclusions, inputs.at("RegistryKey").toString());
        return {};
      }
    } else if (path == "registry-current") {
      if (method == "CommitRegistry" || method == "CommitRegistryDeletion") return {};
    }
    throw std::logic_error("Unexpected WMI write: " + path + "::" + method);
  }
  WmiMethodOutput callMethodRead(const std::string& path, const std::string& method, const WmiRow& = {}) const override {
    if (m_mode == WmiMode::Absent) throwAbsent("callMethodRead " + method);
    if (m_mode == WmiMode::Unavailable) throwUnavailable("callMethodRead " + method);
    if (method != "GetExclusions") throw std::logic_error("Unexpected WMI read method: " + path + "::" + method);
    WmiMethodOutput output;
    if (path == "registry-current" || path == "registry-next") {
      const bool isCurrent = path == "registry-current";
      auto& items = output.arrays["ExcludedKeys"];
      for (const auto& key : m_host->session(isCurrent).registryExclusions) items.push_back({{"RegistryKey", WmiValue::fromString(key)}});
      return output;
    }
    if (path.starts_with("vol-current-") || path.starts_with("vol-next-")) {
      const bool isCurrent = path.starts_with("vol-current-");
      const auto id = path.substr(isCurrent ? std::string_view("vol-current-").size() : std::string_view("vol-next-").size());
      auto& items = output.arrays["ExcludedFiles"];
      for (const auto& file : m_host->session(isCurrent).volumes.at(id).fileExclusions) items.push_back({{"FileName", WmiValue::fromString(file)}});
      return output;
    }
    throw std::logic_error("Unexpected WMI exclusion path: " + path);
  }
  WmiMethodOutput callMethodReadOnce(const std::string& path, const std::string& method, const WmiRow&, std::stop_token) const override {
    if (m_mode == WmiMode::Absent) throwAbsent("callMethodReadOnce " + method);
    if (m_mode == WmiMode::Unavailable) throwUnavailable("callMethodReadOnce " + method);
    if (path == "overlay" && method == "GetOverlayFiles") {
      WmiMethodOutput output;
      output.arrays["OverlayFiles"].push_back(
          {{"FileName", WmiValue::fromString("\\Dirty\\Sample.bin")}, {"FileSize", WmiValue::fromUInt(4096)}});
      return output;
    }
    throw std::logic_error("Unexpected WMI single-dispatch read: " + path + "::" + method);
  }
  void putInstance(const std::string& className, const WmiRow& props, WmiPutMode) const override {
    if (m_mode == WmiMode::Absent) throwAbsent("putInstance " + className);
    if (m_mode == WmiMode::Unavailable) throwUnavailable("putInstance " + className);
    m_host->wmiWrites.push_back(className + "::putInstance");
    if (className == "UWF_RegistryFilter") {
      if (const auto found = props.find("PersistDomainSecretKey"); found != props.end()) m_host->next.persistDomainSecretKey = found->second.toBool();
      if (const auto found = props.find("PersistTSCAL"); found != props.end()) m_host->next.persistTscal = found->second.toBool();
      return;
    }
    if (className == "UWF_Volume") {
      const auto id = parseVolumeId(props.at("VolumeName").toString());
      if (!id) throw std::logic_error("Invalid VolumeName in WMI putInstance");
      MatrixVolume volume;
      volume.driveLetter = props.at("DriveLetter").toString();
      volume.protectedVolume = props.at("Protected").toBool();
      volume.bindByDriveLetter = props.at("BindByDriveLetter").toBool();
      m_host->next.volumes.insert_or_assign(*id, std::move(volume));
      return;
    }
    throw std::logic_error("Unexpected WMI putInstance: " + className);
  }

 private:
  [[noreturn]] static void throwAbsent(const std::string& op) {
    throw WmiInfrastructureError(static_cast<std::int32_t>(WmiErrorCode::InvalidNamespace), op, "UWF WMI namespace is absent");
  }
  [[noreturn]] static void throwUnavailable(const std::string& op) {
    throw WmiTransportError(static_cast<std::int32_t>(WmiErrorCode::TransportFailure), op, "WMI transport unavailable");
  }
  WmiRow filterRow() const {
    return {{"__PATH", WmiValue::fromString("filter")},
            {"CurrentEnabled", WmiValue::fromBool(m_host->current.filterEnabled)},
            {"NextEnabled", WmiValue::fromBool(m_host->next.filterEnabled)},
            {"HORMEnabled", WmiValue::fromBool(m_host->hormEnabled)},
            {"ShutdownPending", WmiValue::fromBool(m_host->shutdownPending)}};
  }
  WmiRow overlayRow() const {
    return {{"__PATH", WmiValue::fromString("overlay")},
            {"OverlayConsumption", WmiValue::fromUInt(m_host->overlayConsumption)},
            {"AvailableSpace", WmiValue::fromUInt(m_host->availableSpace)},
            {"WarningOverlayThreshold", WmiValue::fromUInt(m_host->warningThreshold)},
            {"CriticalOverlayThreshold", WmiValue::fromUInt(m_host->criticalThreshold)}};
  }
  WmiRow overlayConfigRow(const bool isCurrent) const {
    const auto& data = m_host->session(isCurrent);
    return {{"__PATH", WmiValue::fromString(isCurrent ? "config-current" : "config-next")},
            {"CurrentSession", WmiValue::fromBool(isCurrent)},
            {"Type", WmiValue::fromUInt(data.overlayType)},
            {"MaximumSize", WmiValue::fromUInt(data.maximumOverlaySize)}};
  }
  WmiRow registryRow(const bool isCurrent) const {
    const auto& data = m_host->session(isCurrent);
    return {{"__PATH", WmiValue::fromString(isCurrent ? "registry-current" : "registry-next")},
            {"CurrentSession", WmiValue::fromBool(isCurrent)},
            {"PersistDomainSecretKey", WmiValue::fromBool(data.persistDomainSecretKey)},
            {"PersistTSCAL", WmiValue::fromBool(data.persistTscal)}};
  }
  WmiRow servicingRow(const bool isCurrent) const {
    const auto& data = m_host->session(isCurrent);
    return {{"__PATH", WmiValue::fromString(isCurrent ? "servicing-current" : "servicing-next")},
            {"CurrentSession", WmiValue::fromBool(isCurrent)},
            {"ServicingEnabled", WmiValue::fromBool(data.servicingEnabled)}};
  }
  static WmiRow volumeRow(const bool isCurrent, const std::string& id, const MatrixVolume& volume) {
    WmiRow row{{"__PATH", WmiValue::fromString((isCurrent ? "vol-current-" : "vol-next-") + id)},
               {"CurrentSession", WmiValue::fromBool(isCurrent)},
               {"VolumeName", WmiValue::fromString("Volume{" + id + '}')},
               {"Protected", WmiValue::fromBool(volume.protectedVolume)},
               {"BindByDriveLetter", WmiValue::fromBool(volume.bindByDriveLetter)},
               {"CommitPending", WmiValue::fromBool(false)}};
    if (!volume.wmiMissingDriveLetter)
      row["DriveLetter"] = volume.wmiNullDriveLetter ? WmiValue{} : WmiValue::fromString(volume.driveLetter);
    return row;
  }

  std::shared_ptr<MatrixHost> m_host;
  WmiMode m_mode;
};

class MatrixCspTransport final : public DmCspTransport {
 public:
  MatrixCspTransport(std::shared_ptr<MatrixHost> host, const CspMode mode) : m_host(std::move(host)), m_mode(mode) {}

  DmCspAvailability availability() const override {
    switch (m_mode) {
      case CspMode::Available:
      case CspMode::AbsentClass:
      case CspMode::UnavailableRpc:
        return DmCspAvailability::Available;
      case CspMode::AbsentTransport:
        return DmCspAvailability::Unsupported;
      case CspMode::UnavailableTransport:
        return DmCspAvailability::Unavailable;
    }
    return DmCspAvailability::Unavailable;
  }

  DmCspReply process(const QString& xml, const QStringList&) override {
    m_host->cspRequests.push_back(xml);
    if (m_mode == CspMode::AbsentClass) return {0x80040154u, {}, QStringLiteral("UWF CSP class is not registered"), true};
    if (m_mode == CspMode::UnavailableRpc) return {0x800706bau, {}, QStringLiteral("CSP RPC endpoint unavailable"), false};
    if (m_mode != CspMode::Available) return {0x80004005u, {}, QStringLiteral("CSP transport unavailable"), false};

    const auto cmd = parseCommand(xml);
    if (cmd.parents.size() < 2 || cmd.parents[0] != u"UnifiedWriteFilter") return {0x86000002u, {}, QStringLiteral("Unknown CSP root"), true};
    const bool isCurrent = cmd.parents[1] == u"CurrentSession";
    auto& session = m_host->session(isCurrent);

    if (cmd.action == u"parm-query") {
      if (cmd.parents.size() == 2) {
        if (cmd.name == u"FilterEnabled") return okRead(scalarXml(cmd.parents, cmd.name, u"boolean", boolText(session.filterEnabled)));
        if (cmd.name == u"ShutdownPending") return okRead(scalarXml(cmd.parents, cmd.name, u"boolean", boolText(m_host->shutdownPending)));
        if (cmd.name == u"HORMEnabled") return okRead(scalarXml(cmd.parents, cmd.name, u"boolean", boolText(m_host->hormEnabled)));
        if (cmd.name == u"PersistDomainSecretKey") return okRead(scalarXml(cmd.parents, cmd.name, u"boolean", boolText(session.persistDomainSecretKey)));
        if (cmd.name == u"OverlayCommit") return okRead(scalarXml(cmd.parents, cmd.name, u"boolean", boolText(m_host->overlayCommit)));
        if (cmd.name == u"OverlayType") return okRead(scalarXml(cmd.parents, cmd.name, u"integer", QString::number(session.overlayType)));
        if (cmd.name == u"MaximumOverlaySize") return okRead(scalarXml(cmd.parents, cmd.name, u"integer", QString::number(session.maximumOverlaySize)));
        if (cmd.name == u"OverlayFlags") return okRead(scalarXml(cmd.parents, cmd.name, u"integer", QString::number(session.overlayFlags)));
        if (cmd.name == u"WarningOverlayThreshold") return okRead(scalarXml(cmd.parents, cmd.name, u"integer", QString::number(m_host->warningThreshold)));
        if (cmd.name == u"CriticalOverlayThreshold") return okRead(scalarXml(cmd.parents, cmd.name, u"integer", QString::number(m_host->criticalThreshold)));
        if (cmd.name == u"OverlayConsumption") return okRead(scalarXml(cmd.parents, cmd.name, u"integer", QString::number(m_host->overlayConsumption)));
        if (cmd.name == u"AvailableOverlaySpace") return okRead(scalarXml(cmd.parents, cmd.name, u"integer", QString::number(m_host->availableSpace)));
        if (cmd.name == u"ResetPersistentState") return okRead(scalarXml(cmd.parents, cmd.name, u"integer", QString::number(m_host->resetPersistentState)));
        if (cmd.name == u"ResetPersistentStateSavedMode") return okRead(scalarXml(cmd.parents, cmd.name, u"integer", QString::number(session.savedMode)));
      } else if (cmd.parents.size() == 4 && cmd.parents[2] == u"Volume") {
        const auto id = decoded(cmd.parents[3]);
        const auto found = session.volumes.find(id);
        if (found == session.volumes.end()) return {0x80070002u, {}, QStringLiteral("Volume not found"), true};
        if (cmd.name == u"DriveLetter") {
          if (found->second.driveLetter.empty()) return {0x80070002u, {}, QStringLiteral("DriveLetter not present"), true};
          return okRead(scalarXml(cmd.parents, cmd.name, u"string", QString::fromStdString(found->second.driveLetter)));
        }
        if (cmd.name == u"Protected") return okRead(scalarXml(cmd.parents, cmd.name, u"boolean", boolText(found->second.protectedVolume)));
        if (cmd.name == u"BindByDriveLetter") return okRead(scalarXml(cmd.parents, cmd.name, u"boolean", boolText(found->second.bindByDriveLetter)));
        if (cmd.name == u"SwapfileSize") return okRead(scalarXml(cmd.parents, cmd.name, u"integer", QString::number(found->second.swapfileSize)));
      }
      return {0x86000002u, {}, QStringLiteral("Unknown CSP parameter query"), true};
    }

    if (cmd.action == u"characteristic-query") {
      auto path = cmd.parents;
      path << cmd.name;
      if (cmd.parents.size() == 2 && cmd.name == u"Volume") {
        QStringList ids;
        for (const auto& [id, _] : session.volumes) ids << QString::fromStdString(id);
        return okRead(childrenCharacteristicsXml(path, ids));
      }
      if (cmd.parents.size() == 2 && cmd.name == u"RegistryExclusions") {
        return okRead(exclusionsXml(path, session.registryExclusions));
      }
      if (cmd.parents.size() == 4 && cmd.parents[2] == u"Volume" && cmd.name == u"Exclusions") {
        const auto id = decoded(cmd.parents[3]);
        const auto found = session.volumes.find(id);
        if (found == session.volumes.end()) return {0x80070002u, {}, QStringLiteral("Volume not found"), true};
        return okRead(exclusionsXml(path, found->second.fileExclusions));
      }
      return {0x86000002u, {}, QStringLiteral("Unknown CSP characteristic query"), true};
    }

    if (cmd.action == u"characteristic" && cmd.parents.size() == 3 && cmd.parents[2] == u"Volume") {
      const auto id = decoded(cmd.name);
      if (m_host->next.volumes.contains(id)) return {0x80004005u, {}, QStringLiteral("Volume already registered"), true};
      MatrixVolume volume;
      volume.protectedVolume = false;
      volume.bindByDriveLetter = false;
      m_host->next.volumes.emplace(id, std::move(volume));
      return okWrite();
    }

    if (cmd.action == u"parm") {
      if (cmd.parents.size() == 2) {
        if (cmd.name == u"FilterEnabled") m_host->next.filterEnabled = parseBool(cmd.value);
        else if (cmd.name == u"HORMEnabled") m_host->hormEnabled = parseBool(cmd.value);
        else if (cmd.name == u"ServicingEnabled") m_host->next.servicingEnabled = parseBool(cmd.value);
        else if (cmd.name == u"PersistDomainSecretKey") m_host->next.persistDomainSecretKey = parseBool(cmd.value);
        else if (cmd.name == u"PersistTSCAL") m_host->next.persistTscal = parseBool(cmd.value);
        else if (cmd.name == u"OverlayCommit") m_host->overlayCommit = parseBool(cmd.value);
        else if (cmd.name == u"OverlayType") m_host->next.overlayType = cmd.value.toUInt();
        else if (cmd.name == u"MaximumOverlaySize") m_host->next.maximumOverlaySize = cmd.value.toUInt();
        else if (cmd.name == u"OverlayFlags") m_host->next.overlayFlags = cmd.value.toUInt();
        else if (cmd.name == u"WarningOverlayThreshold") m_host->warningThreshold = cmd.value.toUInt();
        else if (cmd.name == u"CriticalOverlayThreshold") m_host->criticalThreshold = cmd.value.toUInt();
        else if (cmd.name == u"ResetPersistentState") m_host->resetPersistentState = cmd.value.toUInt();
        else if (cmd.name == u"ResetPersistentStateSavedMode") m_host->next.savedMode = cmd.value.toUInt();
        else return {0x86000002u, {}, QStringLiteral("Unknown CSP scalar write"), true};
        return okWrite();
      }
      if (cmd.parents.size() == 3 && cmd.parents[2] == u"RegistryExclusions") {
        MatrixHost::addUnique(m_host->next.registryExclusions, cmd.value.toUtf8().toStdString());
        return okWrite();
      }
      if (cmd.parents.size() == 4 && cmd.parents[2] == u"Volume") {
        const auto id = decoded(cmd.parents[3]);
        const auto found = m_host->next.volumes.find(id);
        if (found == m_host->next.volumes.end()) return {0x80070002u, {}, QStringLiteral("Volume not found"), true};
        if (cmd.name == u"Protected") found->second.protectedVolume = parseBool(cmd.value);
        else if (cmd.name == u"BindByDriveLetter") found->second.bindByDriveLetter = parseBool(cmd.value);
        else if (cmd.name == u"SwapfileSize") found->second.swapfileSize = cmd.value.toUInt();
        else return {0x86000002u, {}, QStringLiteral("Unknown CSP volume write"), true};
        return okWrite();
      }
      if (cmd.parents.size() == 5 && cmd.parents[2] == u"Volume" && cmd.parents[4] == u"Exclusions") {
        const auto id = decoded(cmd.parents[3]);
        const auto found = m_host->next.volumes.find(id);
        if (found == m_host->next.volumes.end()) return {0x80070002u, {}, QStringLiteral("Volume not found"), true};
        MatrixHost::addUnique(found->second.fileExclusions, cmd.value.toUtf8().toStdString());
        return okWrite();
      }
      return {0x86000002u, {}, QStringLiteral("Unknown CSP write path"), true};
    }

    if (cmd.action == u"noparm") {
      if (cmd.parents.size() == 3 && cmd.parents[2] == u"RegistryExclusions") {
        MatrixHost::removeItem(m_host->next.registryExclusions, decoded(cmd.name));
        return okWrite();
      }
      if (cmd.parents.size() == 5 && cmd.parents[2] == u"Volume" && cmd.parents[4] == u"Exclusions") {
        const auto id = decoded(cmd.parents[3]);
        const auto found = m_host->next.volumes.find(id);
        if (found == m_host->next.volumes.end()) return {0x80070002u, {}, QStringLiteral("Volume not found"), true};
        MatrixHost::removeItem(found->second.fileExclusions, decoded(cmd.name));
        return okWrite();
      }
    }
    return {0x86000002u, {}, QStringLiteral("Unhandled CSP command"), true};
  }

 private:
  struct ParsedCommand {
    QString action;
    QStringList parents;
    QString name;
    QString value;
  };
  static ParsedCommand parseCommand(const QString& xml) {
    QXmlStreamReader reader(xml);
    QStringList characteristics;
    ParsedCommand result;
    while (!reader.atEnd()) {
      reader.readNext();
      if (!reader.isStartElement()) continue;
      const auto elem = reader.name().toString();
      if (elem == u"wap-provisioningdoc") continue;
      const auto attrs = reader.attributes();
      if (elem == u"characteristic") {
        characteristics << attrs.value(u"type").toString();
      } else {
        result.action = elem;
        result.parents = characteristics;
        result.name = attrs.value(elem == u"characteristic-query" ? u"type" : u"name").toString();
        result.value = attrs.value(u"value").toString();
        return result;
      }
    }
    if (!characteristics.isEmpty()) {
      result.action = QStringLiteral("characteristic");
      result.name = characteristics.takeLast();
      result.parents = characteristics;
    }
    return result;
  }
  static std::string decoded(const QString& segment) { return QUrl::fromPercentEncoding(segment.toUtf8()).toUtf8().toStdString(); }
  static QString boolText(const bool value) { return value ? QStringLiteral("-1") : QStringLiteral("0"); }
  static bool parseBool(const QString& text) { return text == u"-1" || text == u"1" || text.compare(u"true", Qt::CaseInsensitive) == 0; }
  DmCspReply okRead(QString xml) {
    ++m_host->cspSuccessfulReads;
    return {0, std::move(xml), {}, true};
  }
  DmCspReply okWrite() {
    ++m_host->cspSuccessfulWrites;
    return {0, QStringLiteral("<wap-provisioningdoc/>"), {}, true};
  }
  static QString scalarXml(const QStringList& path, const QString& leaf, const QStringView datatype, const QString& value) {
    QString xml;
    QXmlStreamWriter writer(&xml);
    writer.writeStartElement(u"wap-provisioningdoc");
    for (const auto& segment : path) {
      writer.writeStartElement(u"characteristic");
      writer.writeAttribute(u"type", segment);
    }
    writer.writeStartElement(u"parm");
    writer.writeAttribute(u"name", leaf);
    writer.writeAttribute(u"datatype", datatype);
    writer.writeAttribute(u"value", value);
    writer.writeEndElement();
    for (qsizetype i = 0; i <= path.size(); ++i) writer.writeEndElement();
    return xml;
  }
  static QString childrenCharacteristicsXml(const QStringList& path, const QStringList& children) {
    QString xml;
    QXmlStreamWriter writer(&xml);
    writer.writeStartElement(u"wap-provisioningdoc");
    for (const auto& segment : path) {
      writer.writeStartElement(u"characteristic");
      writer.writeAttribute(u"type", segment);
    }
    for (const auto& child : children) {
      writer.writeStartElement(u"characteristic");
      writer.writeAttribute(u"type", child);
      writer.writeEndElement();
    }
    for (qsizetype i = 0; i <= path.size(); ++i) writer.writeEndElement();
    return xml;
  }
  static QString exclusionsXml(const QStringList& path, const std::vector<std::string>& items) {
    QString xml;
    QXmlStreamWriter writer(&xml);
    writer.writeStartElement(u"wap-provisioningdoc");
    for (const auto& segment : path) {
      writer.writeStartElement(u"characteristic");
      writer.writeAttribute(u"type", segment);
    }
    for (const auto& item : items) {
      const auto text = QString::fromStdString(item);
      writer.writeStartElement(u"parm");
      writer.writeAttribute(u"name", QString::fromLatin1(QUrl::toPercentEncoding(text)));
      writer.writeAttribute(u"datatype", u"string");
      writer.writeAttribute(u"value", text);
      writer.writeEndElement();
    }
    for (qsizetype i = 0; i <= path.size(); ++i) writer.writeEndElement();
    return xml;
  }

  std::shared_ptr<MatrixHost> m_host;
  CspMode m_mode;
};

thread_local MatrixHost* activeNativeHost = nullptr;
struct NativeHostLease {
  explicit NativeHostLease(std::shared_ptr<MatrixHost> host) : owned(std::move(host)), prior(std::exchange(activeNativeHost, owned.get())) {}
  ~NativeHostLease() { activeNativeHost = prior; }
  std::shared_ptr<MatrixHost> owned;
  MatrixHost* prior;
};

HRESULT fillNativeStringArray(const std::vector<std::string>& items, native::StringArray* output) {
  if (items.empty()) return S_OK;
  output->items = static_cast<BSTR*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, items.size() * sizeof(BSTR)));
  if (!output->items) return E_OUTOFMEMORY;
  output->capacity = static_cast<std::int32_t>(items.size());
  for (const auto& item : items) {
    const auto wide = utf8ToWide(item);
    output->items[output->count] = SysAllocStringLen(wide.data(), static_cast<UINT>(wide.size()));
    if (!output->items[output->count]) return E_OUTOFMEMORY;
    ++output->count;
  }
  return S_OK;
}
void __cdecl nativeReleaseMemory(void* value) { HeapFree(GetProcessHeap(), 0, value); }
HRESULT __cdecl nativeGetFilter(const bool current, bool* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->session(current).filterEnabled;
  return S_OK;
}
HRESULT __cdecl nativeSetFilter(const bool value) {
  activeNativeHost->nativeWrites.push_back("SetFilterEnabled");
  activeNativeHost->next.filterEnabled = value;
  return S_OK;
}
HRESULT __cdecl nativeGetShutdownPending(bool* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->shutdownPending;
  return S_OK;
}
HRESULT __cdecl nativeGetHorm(bool* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->hormEnabled;
  return S_OK;
}
HRESULT __cdecl nativeSetHorm(const bool value) {
  activeNativeHost->nativeWrites.push_back("SetHormEnabled");
  activeNativeHost->hormEnabled = value;
  return S_OK;
}
HRESULT __cdecl nativeGetServicing(const bool current, bool* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->session(current).servicingEnabled;
  return S_OK;
}
HRESULT __cdecl nativeGetDomainSecret(const bool current, bool* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->session(current).persistDomainSecretKey;
  return S_OK;
}
HRESULT __cdecl nativeSetDomainSecret(const bool value) {
  activeNativeHost->nativeWrites.push_back("SetPersistDomainSecretKey");
  activeNativeHost->next.persistDomainSecretKey = value;
  return S_OK;
}
HRESULT __cdecl nativeGetTscal(const bool current, bool* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->session(current).persistTscal;
  return S_OK;
}
HRESULT __cdecl nativeSetTscal(const bool value) {
  activeNativeHost->nativeWrites.push_back("SetPersistTSCAL");
  activeNativeHost->next.persistTscal = value;
  return S_OK;
}
HRESULT __cdecl nativeGetOverlayCommit(bool* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->overlayCommit;
  return S_OK;
}
HRESULT __cdecl nativeSetOverlayCommit(const bool value) {
  activeNativeHost->nativeWrites.push_back("SetOverlayCommitState");
  activeNativeHost->overlayCommit = value;
  return S_OK;
}
HRESULT __cdecl nativeGetOverlayType(const bool current, ULONG* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->session(current).overlayType;
  return S_OK;
}
HRESULT __cdecl nativeSetOverlayType(const ULONG value) {
  activeNativeHost->nativeWrites.push_back("SetOverlayType");
  activeNativeHost->next.overlayType = value;
  return S_OK;
}
HRESULT __cdecl nativeGetMaximumSize(const bool current, ULONG* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->session(current).maximumOverlaySize;
  return S_OK;
}
HRESULT __cdecl nativeSetMaximumSize(const ULONG value) {
  activeNativeHost->nativeWrites.push_back("SetOverlayMaximumSize");
  activeNativeHost->next.maximumOverlaySize = value;
  return S_OK;
}
HRESULT __cdecl nativeGetWarning(ULONG* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->warningThreshold;
  return S_OK;
}
HRESULT __cdecl nativeSetWarning(const ULONG value) {
  activeNativeHost->nativeWrites.push_back("SetWarningThreshold");
  activeNativeHost->warningThreshold = value;
  return S_OK;
}
HRESULT __cdecl nativeGetCritical(ULONG* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->criticalThreshold;
  return S_OK;
}
HRESULT __cdecl nativeSetCritical(const ULONG value) {
  activeNativeHost->nativeWrites.push_back("SetCriticalThreshold");
  activeNativeHost->criticalThreshold = value;
  return S_OK;
}
HRESULT __cdecl nativeGetOverlayFlags(const bool current, ULONG* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->session(current).overlayFlags;
  return S_OK;
}
HRESULT __cdecl nativeSetOverlayFlags(const ULONG value) {
  activeNativeHost->nativeWrites.push_back("SetOverlayFlags");
  activeNativeHost->next.overlayFlags = value;
  return S_OK;
}
HRESULT __cdecl nativeGetReset(ULONG* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->resetPersistentState;
  return S_OK;
}
HRESULT __cdecl nativeSetReset(const ULONG value) {
  activeNativeHost->nativeWrites.push_back("SetResetPersistentOverlay");
  activeNativeHost->resetPersistentState = value;
  return S_OK;
}
HRESULT __cdecl nativeGetSavedMode(const bool current, ULONG* value) {
  ++activeNativeHost->nativeReadCalls;
  *value = activeNativeHost->session(current).savedMode;
  return S_OK;
}
HRESULT __cdecl nativeSetSavedMode(const ULONG value) {
  activeNativeHost->nativeWrites.push_back("SetResetPersistentOverlaySavedMode");
  activeNativeHost->next.savedMode = value;
  return S_OK;
}
HRESULT __cdecl nativeGetUsage(ULONG* consumption, ULONG* available) {
  ++activeNativeHost->nativeReadCalls;
  *consumption = activeNativeHost->overlayConsumption;
  *available = activeNativeHost->availableSpace;
  return S_OK;
}
HRESULT __cdecl nativeGetVolumes(const bool current, native::StringArray* output) {
  ++activeNativeHost->nativeReadCalls;
  std::vector<std::string> ids;
  for (const auto& [id, _] : activeNativeHost->session(current).volumes) ids.push_back(id);
  return fillNativeStringArray(ids, output);
}
HRESULT __cdecl nativeGetDriveLetter(const bool current, const wchar_t* id, wchar_t** output) {
  ++activeNativeHost->nativeReadCalls;
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto& volumes = activeNativeHost->session(current).volumes;
  const auto found = volumes.find(key);
  if (found == volumes.end() || found->second.driveLetter.empty()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  const auto wide = utf8ToWide(found->second.driveLetter);
  *output = static_cast<wchar_t*>(HeapAlloc(GetProcessHeap(), 0, (wide.size() + 1) * sizeof(wchar_t)));
  if (!*output) return E_OUTOFMEMORY;
  std::copy(wide.c_str(), wide.c_str() + wide.size() + 1, *output);
  return S_OK;
}
HRESULT __cdecl nativeGetVolumeProtected(const bool current, const wchar_t* id, bool* value) {
  ++activeNativeHost->nativeReadCalls;
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto& volumes = activeNativeHost->session(current).volumes;
  const auto found = volumes.find(key);
  if (found == volumes.end() || found->second.nativeMissingProtected) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  *value = found->second.protectedVolume;
  return S_OK;
}
HRESULT __cdecl nativeGetVolumeBind(const bool current, const wchar_t* id, bool* value) {
  ++activeNativeHost->nativeReadCalls;
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto& volumes = activeNativeHost->session(current).volumes;
  const auto found = volumes.find(key);
  if (found == volumes.end()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  *value = found->second.bindByDriveLetter;
  return S_OK;
}
HRESULT __cdecl nativeDoesVolumeExist(const bool current, const wchar_t* id) {
  ++activeNativeHost->nativeReadCalls;
  const auto key = normalizeVolumeId(wideToUtf8(id));
  return activeNativeHost->session(current).volumes.contains(key) ? S_OK : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}
HRESULT __cdecl nativeAddVolume(const wchar_t* id) {
  activeNativeHost->nativeWrites.push_back("AddVolume");
  const auto key = normalizeVolumeId(wideToUtf8(id));
  if (activeNativeHost->next.volumes.contains(key)) return E_FAIL;
  MatrixVolume volume;
  volume.protectedVolume = false;
  volume.bindByDriveLetter = false;
  activeNativeHost->next.volumes.emplace(key, std::move(volume));
  return S_OK;
}
HRESULT __cdecl nativeRemoveVolume(const wchar_t* id) {
  activeNativeHost->nativeWrites.push_back("RemoveVolume");
  const auto key = normalizeVolumeId(wideToUtf8(id));
  if (activeNativeHost->next.volumes.erase(key) == 0) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  return S_OK;
}
HRESULT __cdecl nativeSetVolumeProtected(const wchar_t* id, const bool value) {
  activeNativeHost->nativeWrites.push_back("SetVolumeProtected");
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto found = activeNativeHost->next.volumes.find(key);
  if (found == activeNativeHost->next.volumes.end()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  found->second.protectedVolume = value;
  return S_OK;
}
HRESULT __cdecl nativeSetVolumeBind(const wchar_t* id, const bool value) {
  activeNativeHost->nativeWrites.push_back("SetVolumeBindByDriveLetter");
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto found = activeNativeHost->next.volumes.find(key);
  if (found == activeNativeHost->next.volumes.end()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  found->second.bindByDriveLetter = value;
  return S_OK;
}
HRESULT __cdecl nativeGetFileExclusions(const bool current, const wchar_t* id, native::StringArray* output) {
  ++activeNativeHost->nativeReadCalls;
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto& volumes = activeNativeHost->session(current).volumes;
  const auto found = volumes.find(key);
  if (found == volumes.end()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  return fillNativeStringArray(found->second.fileExclusions, output);
}
HRESULT __cdecl nativeAddFileExclusion(const wchar_t* id, const wchar_t* path) {
  activeNativeHost->nativeWrites.push_back("AddFileExclusion");
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto found = activeNativeHost->next.volumes.find(key);
  if (found == activeNativeHost->next.volumes.end()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  MatrixHost::addUnique(found->second.fileExclusions, wideToUtf8(path));
  return S_OK;
}
HRESULT __cdecl nativeRemoveFileExclusion(const wchar_t* id, const wchar_t* path) {
  activeNativeHost->nativeWrites.push_back("RemoveFileExclusion");
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto found = activeNativeHost->next.volumes.find(key);
  if (found == activeNativeHost->next.volumes.end()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  MatrixHost::removeItem(found->second.fileExclusions, wideToUtf8(path));
  return S_OK;
}
HRESULT __cdecl nativeGetRegistryExclusions(const bool current, native::StringArray* output) {
  ++activeNativeHost->nativeReadCalls;
  return fillNativeStringArray(activeNativeHost->session(current).registryExclusions, output);
}
HRESULT __cdecl nativeAddRegistryExclusion(const wchar_t* key) {
  activeNativeHost->nativeWrites.push_back("AddRegExclusion");
  MatrixHost::addUnique(activeNativeHost->next.registryExclusions, wideToUtf8(key));
  return S_OK;
}
HRESULT __cdecl nativeRemoveRegistryExclusion(const wchar_t* key) {
  activeNativeHost->nativeWrites.push_back("RemoveRegExclusion");
  MatrixHost::removeItem(activeNativeHost->next.registryExclusions, wideToUtf8(key));
  return S_OK;
}
HRESULT __cdecl nativeCommitFile(const wchar_t*, const wchar_t*) {
  activeNativeHost->nativeWrites.push_back("CommitFile");
  return S_OK;
}
HRESULT __cdecl nativeCommitFileDeletion(const wchar_t* id, const wchar_t*) {
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto found = activeNativeHost->current.volumes.find(key);
  if (found == activeNativeHost->current.volumes.end() || found->second.driveLetter.empty()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  activeNativeHost->nativeWrites.push_back("CommitFileDeletion");
  return S_OK;
}
HRESULT __cdecl nativeCommitRegistry(const bool, const wchar_t*, const wchar_t*) {
  activeNativeHost->nativeWrites.push_back("CommitRegistry");
  return S_OK;
}
HRESULT __cdecl nativeCommitRegistryDeletion(const bool, const wchar_t*, const wchar_t*) {
  activeNativeHost->nativeWrites.push_back("CommitRegistryDeletion");
  return S_OK;
}
HRESULT __cdecl nativeGetSwapfileSize(const bool current, const wchar_t* id, ULONG* value) {
  ++activeNativeHost->nativeReadCalls;
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto& volumes = activeNativeHost->session(current).volumes;
  const auto found = volumes.find(key);
  if (found == volumes.end()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  *value = found->second.swapfileSize;
  return S_OK;
}
HRESULT __cdecl nativeSetSwapfileSize(const wchar_t* id, const ULONG value) {
  activeNativeHost->nativeWrites.push_back("SetVolumeSwapfileSize");
  const auto key = normalizeVolumeId(wideToUtf8(id));
  const auto found = activeNativeHost->next.volumes.find(key);
  if (found == activeNativeHost->next.volumes.end()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
  found->second.swapfileSize = value;
  return S_OK;
}
HRESULT __cdecl nativeResetSettings() {
  activeNativeHost->nativeWrites.push_back("ResetSettings");
  return S_OK;
}
HRESULT __cdecl nativeShutdown() {
  activeNativeHost->nativeWrites.push_back("ShutdownSystem");
  return S_OK;
}
HRESULT __cdecl nativeRestart() {
  activeNativeHost->nativeWrites.push_back("RestartSystem");
  return S_OK;
}

std::shared_ptr<NativeUwfBackend> makeNativeBackend(const std::shared_ptr<MatrixHost>& host, const NativeMode mode) {
  NativeUwfBindings bindings;
  if (mode == NativeMode::Absent) {
    bindings.unavailableCode = ERROR_MOD_NOT_FOUND;
    bindings.unavailableReason = "The UWF native configuration DLL is not installed";
    return std::make_shared<NativeUwfBackend>(std::move(bindings));
  }
  if (mode == NativeMode::Unavailable) {
    bindings.unavailableCode = ERROR_ACCESS_DENIED;
    bindings.unavailableReason = "The UWF native configuration DLL could not be loaded";
    return std::make_shared<NativeUwfBackend>(std::move(bindings));
  }
  const auto lease = std::make_shared<NativeHostLease>(host);
  bindings.supportsTscalObservation = false;
  bindings.resolveExport = [lease](const std::string_view symbol) -> NativeUwfProcedure {
    (void)lease;
    if (symbol == "UwfCfgGetFilterEnabled") return reinterpret_cast<NativeUwfProcedure>(nativeGetFilter);
    if (symbol == "UwfCfgSetFilterEnabled") return reinterpret_cast<NativeUwfProcedure>(nativeSetFilter);
    if (symbol == "UwfCfgGetShutdownPending") return reinterpret_cast<NativeUwfProcedure>(nativeGetShutdownPending);
    if (symbol == "UwfCfgGetHormEnabled") return reinterpret_cast<NativeUwfProcedure>(nativeGetHorm);
    if (symbol == "UwfCfgSetHormEnabled") return reinterpret_cast<NativeUwfProcedure>(nativeSetHorm);
    if (symbol == "UwfCfgGetServicingModeEnabled") return reinterpret_cast<NativeUwfProcedure>(nativeGetServicing);
    if (symbol == "UwfCfgGetPersistDomainSecretKey") return reinterpret_cast<NativeUwfProcedure>(nativeGetDomainSecret);
    if (symbol == "UwfCfgSetPersistDomainSecretKey") return reinterpret_cast<NativeUwfProcedure>(nativeSetDomainSecret);
    if (symbol == "UwfCfgGetPersistTSCAL") return reinterpret_cast<NativeUwfProcedure>(nativeGetTscal);
    if (symbol == "UwfCfgSetPersistTSCAL") return reinterpret_cast<NativeUwfProcedure>(nativeSetTscal);
    if (symbol == "UwfCfgGetOverlayCommitState") return reinterpret_cast<NativeUwfProcedure>(nativeGetOverlayCommit);
    if (symbol == "UwfCfgSetOverlayCommitState") return reinterpret_cast<NativeUwfProcedure>(nativeSetOverlayCommit);
    if (symbol == "UwfCfgGetOverlayType") return reinterpret_cast<NativeUwfProcedure>(nativeGetOverlayType);
    if (symbol == "UwfCfgSetOverlayType") return reinterpret_cast<NativeUwfProcedure>(nativeSetOverlayType);
    if (symbol == "UwfCfgGetOverlayMaximumSize") return reinterpret_cast<NativeUwfProcedure>(nativeGetMaximumSize);
    if (symbol == "UwfCfgSetOverlayMaximumSize") return reinterpret_cast<NativeUwfProcedure>(nativeSetMaximumSize);
    if (symbol == "UwfCfgGetWarningThreshold") return reinterpret_cast<NativeUwfProcedure>(nativeGetWarning);
    if (symbol == "UwfCfgSetWarningThreshold") return reinterpret_cast<NativeUwfProcedure>(nativeSetWarning);
    if (symbol == "UwfCfgGetCriticalThreshold") return reinterpret_cast<NativeUwfProcedure>(nativeGetCritical);
    if (symbol == "UwfCfgSetCriticalThreshold") return reinterpret_cast<NativeUwfProcedure>(nativeSetCritical);
    if (symbol == "UwfCfgGetOverlayFlags") return reinterpret_cast<NativeUwfProcedure>(nativeGetOverlayFlags);
    if (symbol == "UwfCfgSetOverlayFlags") return reinterpret_cast<NativeUwfProcedure>(nativeSetOverlayFlags);
    if (symbol == "UwfCfgGetResetPersistentOverlay") return reinterpret_cast<NativeUwfProcedure>(nativeGetReset);
    if (symbol == "UwfCfgSetResetPersistentOverlay") return reinterpret_cast<NativeUwfProcedure>(nativeSetReset);
    if (symbol == "UwfCfgGetResetPersistentOverlaySavedMode") return reinterpret_cast<NativeUwfProcedure>(nativeGetSavedMode);
    if (symbol == "UwfCfgSetResetPersistentOverlaySavedMode") return reinterpret_cast<NativeUwfProcedure>(nativeSetSavedMode);
    if (symbol == "UwfCfgGetOverlayInformation") return reinterpret_cast<NativeUwfProcedure>(nativeGetUsage);
    if (symbol == "UwfCfgGetVolumes") return reinterpret_cast<NativeUwfProcedure>(nativeGetVolumes);
    if (symbol == "UwfCfgGetDriveLetter") return reinterpret_cast<NativeUwfProcedure>(nativeGetDriveLetter);
    if (symbol == "UwfCfgGetVolumeProtected") return reinterpret_cast<NativeUwfProcedure>(nativeGetVolumeProtected);
    if (symbol == "UwfCfgGetVolumeBindByDriveLetter") return reinterpret_cast<NativeUwfProcedure>(nativeGetVolumeBind);
    if (symbol == "UwfCfgDoesVolumeExist") return reinterpret_cast<NativeUwfProcedure>(nativeDoesVolumeExist);
    if (symbol == "UwfCfgAddVolume") return reinterpret_cast<NativeUwfProcedure>(nativeAddVolume);
    if (symbol == "UwfCfgRemoveVolume") return reinterpret_cast<NativeUwfProcedure>(nativeRemoveVolume);
    if (symbol == "UwfCfgSetVolumeProtected") return reinterpret_cast<NativeUwfProcedure>(nativeSetVolumeProtected);
    if (symbol == "UwfCfgSetVolumeBindByDriveLetter") return reinterpret_cast<NativeUwfProcedure>(nativeSetVolumeBind);
    if (symbol == "UwfCfgGetFileExclusions") return reinterpret_cast<NativeUwfProcedure>(nativeGetFileExclusions);
    if (symbol == "UwfCfgAddFileExclusion") return reinterpret_cast<NativeUwfProcedure>(nativeAddFileExclusion);
    if (symbol == "UwfCfgRemoveFileExclusion") return reinterpret_cast<NativeUwfProcedure>(nativeRemoveFileExclusion);
    if (symbol == "UwfCfgGetRegExclusions") return reinterpret_cast<NativeUwfProcedure>(nativeGetRegistryExclusions);
    if (symbol == "UwfCfgAddRegExclusion") return reinterpret_cast<NativeUwfProcedure>(nativeAddRegistryExclusion);
    if (symbol == "UwfCfgRemoveRegExclusion") return reinterpret_cast<NativeUwfProcedure>(nativeRemoveRegistryExclusion);
    if (symbol == "UwfCfgCommitFile") return reinterpret_cast<NativeUwfProcedure>(nativeCommitFile);
    if (symbol == "UwfCfgCommitFileDeletion") return reinterpret_cast<NativeUwfProcedure>(nativeCommitFileDeletion);
    if (symbol == "UwfCfgCommitRegistry") return reinterpret_cast<NativeUwfProcedure>(nativeCommitRegistry);
    if (symbol == "UwfCfgCommitRegistryDeletion") return reinterpret_cast<NativeUwfProcedure>(nativeCommitRegistryDeletion);
    if (symbol == "UwfCfgGetVolumeSwapfileSize") return reinterpret_cast<NativeUwfProcedure>(nativeGetSwapfileSize);
    if (symbol == "UwfCfgSetVolumeSwapfileSize") return reinterpret_cast<NativeUwfProcedure>(nativeSetSwapfileSize);
    if (symbol == "UwfCfgResetSettings") return reinterpret_cast<NativeUwfProcedure>(nativeResetSettings);
    if (symbol == "UwfCfgShutdownSystem") return reinterpret_cast<NativeUwfProcedure>(nativeShutdown);
    if (symbol == "UwfCfgRestartSystem") return reinterpret_cast<NativeUwfProcedure>(nativeRestart);
    return nullptr;
  };
  bindings.resolveImport = [lease](const std::string_view symbol) -> NativeUwfProcedure {
    (void)lease;
    return symbol == "free" || symbol == "??_V@YAXPEAX@Z" ? reinterpret_cast<NativeUwfProcedure>(nativeReleaseMemory) : nullptr;
  };
  return std::make_shared<NativeUwfBackend>(std::move(bindings));
}

struct ThreeBackendRig {
  std::shared_ptr<MatrixHost> host = std::make_shared<MatrixHost>();
  std::shared_ptr<MatrixWmiOperations> wmiOps;
  std::shared_ptr<MatrixCspTransport> cspTransport;
  std::shared_ptr<UwfTransport> router;
  std::shared_ptr<Uwf> system;
  std::shared_ptr<MatrixVolumeRepository> volumes = std::make_shared<MatrixVolumeRepository>();
  std::unique_ptr<app::ApplicationStateSource> stateSource;

  ThreeBackendRig(const WmiMode wmiMode, const CspMode cspMode, const NativeMode nativeMode)
      : wmiOps(std::make_shared<MatrixWmiOperations>(host, wmiMode)),
        cspTransport(std::make_shared<MatrixCspTransport>(host, cspMode)),
        router(std::make_shared<FallbackUwf>(std::vector<std::shared_ptr<Backend>>{
            std::make_shared<WmiUwfBackend>([ops = wmiOps]() -> WmiOperations& { return *ops; }),
            std::make_shared<CspUwfBackend>(cspTransport),
            makeNativeBackend(host, nativeMode),
        })) {
    initialize();
  }

  explicit ThreeBackendRig(const std::vector<SoleBackend>& order)
      : wmiOps(std::make_shared<MatrixWmiOperations>(host, WmiMode::Available)),
        cspTransport(std::make_shared<MatrixCspTransport>(host, CspMode::Available)) {
    std::vector<std::shared_ptr<Backend>> backends;
    backends.reserve(order.size());
    for (const auto kind : order) {
      switch (kind) {
        case SoleBackend::Wmi:
          backends.push_back(std::make_shared<WmiUwfBackend>([ops = wmiOps]() -> WmiOperations& { return *ops; }));
          break;
        case SoleBackend::Csp:
          backends.push_back(std::make_shared<CspUwfBackend>(cspTransport));
          break;
        case SoleBackend::Native:
          backends.push_back(makeNativeBackend(host, NativeMode::Available));
          break;
      }
    }
    router = std::make_shared<FallbackUwf>(std::move(backends));
    initialize();
  }

 private:
  void initialize() {
    UwfStateEnvironment env{
        .isAdministrator = [] { return true; },
        .hiberFileExists = [] { return false; },
        .systemVolumeId = [] { return std::string(kPrimaryVolumeId); },
        .romDisposition = [host = this->host](const Context&) { return Response::success(host->romDisposition); },
        .capturedSettingsAvailable = [](const Context&) { return Response::success(true); },
        .shutdownPrivilegeAvailable = [](const Context&) { return Response::success(true); },
        .servicingAdmission = [](const Context&) { return ServicingAdmissionResult{ServicingAdmissionFacts{servicingStatus::notStarted, std::nullopt}}; },
        .currentControlSet = [] { return std::uint32_t{1}; },
    };
    system = composition::uwfWithStateRefresh(router, std::move(env));
    stateSource = app::uwfApplicationStateSource(system, volumes, true);
  }
};

struct BackendTriplet {
  WmiMode wmi;
  CspMode csp;
  NativeMode native;
};

BackendTriplet tripletFor(const SoleBackend sole, const PeerFailureMode peerFailure) {
  const auto wmiOff = peerFailure == PeerFailureMode::Absent ? WmiMode::Absent : WmiMode::Unavailable;
  // Exercise realistic Windows CSP absence (transport present, UWF CSP class unregistered)
  // so reads and writes must fall back through CSP with Effect::None.
  const auto cspOff = peerFailure == PeerFailureMode::Absent ? CspMode::AbsentClass : CspMode::UnavailableRpc;
  const auto nativeOff = peerFailure == PeerFailureMode::Absent ? NativeMode::Absent : NativeMode::Unavailable;
  switch (sole) {
    case SoleBackend::Wmi:
      return {WmiMode::Available, cspOff, nativeOff};
    case SoleBackend::Csp:
      return {wmiOff, CspMode::Available, nativeOff};
    case SoleBackend::Native:
      return {wmiOff, cspOff, NativeMode::Available};
  }
  return {wmiOff, cspOff, nativeOff};
}

UwfStateFacts completeFacts(const MatrixHost& host, const bool activeSession) {
  UwfStateFacts facts;
  facts.administrator = true;
  facts.componentAvailable = true;
  facts.systemVolumeId = kPrimaryVolumeId;
  facts.capturedSettingsAvailable = true;
  facts.runtime.horm = false;
  facts.runtime.controlDevicePresent = activeSession;
  facts.runtime.fullCommit = false;
  facts.runtime.shutdownPrivilegeAvailable = true;
  facts.runtime.servicingStatus = servicingStatus::notStarted;
  facts.runtime.currentControlSet = 1;
  facts.runtime.resetState.set(host.resetPersistentState);
  facts.runtime.warningThreshold = host.warningThreshold;
  facts.runtime.criticalThreshold = host.criticalThreshold;
  facts.runtime.romDisposition = BitFacts::known(0);

  const auto fillSession = [&](SessionStateFacts& dst, const MatrixSession& src, const bool isCurrent) {
    dst.filterEnabled = isCurrent ? activeSession : src.filterEnabled;
    dst.servicingEnabled = isCurrent ? activeSession && src.servicingEnabled : src.servicingEnabled;
    dst.persistDomainSecretKey = src.persistDomainSecretKey;
    dst.persistTscal = src.persistTscal;
    dst.overlayType = src.overlayType;
    dst.maximumOverlaySize = src.maximumOverlaySize;
    dst.overlayFlags = ObservedBitFacts::known(src.overlayFlags);
    dst.savedMode = src.savedMode;
    dst.registryExclusions = src.registryExclusions;
    dst.volumes.emplace();
    for (const auto& [id, volume] : src.volumes) {
      auto& entry = dst.volumes.upsert(id);
      entry.driveLetter = volume.driveLetter;
      entry.protectedVolume = volume.protectedVolume;
      entry.bindByDriveLetter = volume.bindByDriveLetter;
      entry.fileExclusions = volume.fileExclusions;
    }
  };
  fillSession(facts.current, host.current, true);
  fillSession(facts.next, host.next, false);
  facts.targets[kPrimaryVolumeId].volumeEligibility = VolumeAdmission{true, true};
  facts.targets[kPrimaryVolumeId].physicalDriveLetters = std::vector<std::string>{"C:"};
  facts.targets[kPrimaryVolumeId].persistentFileViewReady = true;
  facts.targets[kSecondaryVolumeId].volumeEligibility = VolumeAdmission{true, true};
  facts.targets[kSecondaryVolumeId].physicalDriveLetters = std::vector<std::string>{"D:"};
  facts.targets[kSecondaryVolumeId].persistentFileViewReady = true;
  return facts;
}

class BackendAvailabilityMatrixTests final : public QObject {
  Q_OBJECT

 private slots:
  void noneOfThreeAvailableClassifiesAbsenceVersusTransientFailure_data() {
    QTest::addColumn<int>("wmiMode");
    QTest::addColumn<int>("cspMode");
    QTest::addColumn<int>("nativeMode");
    QTest::addColumn<bool>("expectUninstalled");

    QTest::newRow("all-absent/csp-runtime-missing") << int(WmiMode::Absent) << int(CspMode::AbsentTransport) << int(NativeMode::Absent) << true;
    QTest::newRow("all-absent/csp-class-unregistered") << int(WmiMode::Absent) << int(CspMode::AbsentClass) << int(NativeMode::Absent) << true;
    QTest::newRow("wmi-unavailable/others-absent") << int(WmiMode::Unavailable) << int(CspMode::AbsentClass) << int(NativeMode::Absent) << false;
    QTest::newRow("csp-rpc-unavailable/others-absent") << int(WmiMode::Absent) << int(CspMode::UnavailableRpc) << int(NativeMode::Absent) << false;
    QTest::newRow("csp-transport-unavailable/others-absent") << int(WmiMode::Absent) << int(CspMode::UnavailableTransport) << int(NativeMode::Absent) << false;
    QTest::newRow("native-unavailable/others-absent") << int(WmiMode::Absent) << int(CspMode::AbsentClass) << int(NativeMode::Unavailable) << false;
  }

  void noneOfThreeAvailableClassifiesAbsenceVersusTransientFailure() {
    QFETCH(int, wmiMode);
    QFETCH(int, cspMode);
    QFETCH(int, nativeMode);
    QFETCH(bool, expectUninstalled);

    ThreeBackendRig rig(static_cast<WmiMode>(wmiMode), static_cast<CspMode>(cspMode), static_cast<NativeMode>(nativeMode));
    if (expectUninstalled) {
      const auto state = rig.stateSource->readOperation()({});
      QVERIFY(!state.snapshot.uwfAvailable);
      QCOMPARE(rig.stateSource->observedUwfCapability(), std::optional{app::UwfCapability::Unavailable});
      QCOMPARE(rig.system->stateSnapshot()->componentAvailable, std::optional{false});
    } else {
      bool threw = false;
      try {
        (void)rig.stateSource->readOperation()({});
      } catch (const app::OperationError&) {
        threw = true;
      }
      QVERIFY2(threw, "Transient transport failure must fail refresh rather than report UWF uninstalled");
      QVERIFY(rig.system->stateSnapshot()->refreshFailure.has_value());
      QVERIFY(rig.system->stateSnapshot()->componentAvailable != std::optional{false});
    }
  }

  void soleAvailableBackendRefreshAndStateSourceMatrix_data() {
    QTest::addColumn<int>("sole");
    QTest::addColumn<int>("peerFailure");

    const std::array backends{std::pair{"wmi-only", SoleBackend::Wmi}, std::pair{"csp-only", SoleBackend::Csp}, std::pair{"native-only", SoleBackend::Native}};
    const std::array peerModes{std::pair{"peers-absent", PeerFailureMode::Absent}, std::pair{"peers-unavailable", PeerFailureMode::Unavailable}};
    for (const auto& [backendName, sole] : backends) {
      for (const auto& [peerName, peerFailure] : peerModes) {
        QTest::addRow("%s/%s", backendName, peerName) << int(sole) << int(peerFailure);
      }
    }
  }

  void soleAvailableBackendRefreshAndStateSourceMatrix() {
    QFETCH(int, sole);
    QFETCH(int, peerFailure);
    const auto active = static_cast<SoleBackend>(sole);
    const auto peers = static_cast<PeerFailureMode>(peerFailure);
    if (active == SoleBackend::Native) {
      if constexpr (sizeof(void*) != 8) QSKIP("The Native UWF backend requires the verified x64 ABI");
    }

    const auto modes = tripletFor(active, peers);
    if (active == SoleBackend::Wmi && peers == PeerFailureMode::Unavailable) {
      // With an installed CSP whose RPC fails mid-read on OverlayCommit while
      // Current.FilterEnabled is active, global refresh stays fail-closed.
      {
        ThreeBackendRig rpcRig(WmiMode::Available, CspMode::UnavailableRpc, NativeMode::Unavailable);
        bool threw = false;
        try {
          (void)rpcRig.stateSource->readOperation()({});
        } catch (const app::OperationError&) {
          threw = true;
        }
        QVERIFY(threw);
        QCOMPARE(rpcRig.system->stateSnapshot()->componentAvailable, std::optional{true});
        QVERIFY(rpcRig.system->stateSnapshot()->refreshFailure.has_value());
        QCOMPARE(rpcRig.system->stateSnapshot()->refreshFailure->kind, ErrorKind::Unavailable);
      }

      // When peer transports are absent or unavailable without dispatching a runtime
      // failure (including CSP REGDB_E_CLASSNOTREG + Native unavailable), WMI-only
      // refresh completes while keeping OverlayFlags fail-closed (Unknown/Failed):
      // - Current=Disk proves ROM inactive (Normal / None),
      // - Current=RAM leaves persistence Unknown and blocks ordinary CLI/system writes
      //   with Unavailable (exit 1722) and zero WMI mutations.
      for (const auto cspPeer : {CspMode::UnavailableTransport, CspMode::AbsentClass}) {
        for (const auto currentType : {core::OverlayType::Disk, core::OverlayType::RAM}) {
          ThreeBackendRig rig(WmiMode::Available, cspPeer, NativeMode::Unavailable);
          rig.host->current.overlayType = static_cast<std::uint32_t>(currentType);
          const auto state = rig.stateSource->readOperation()({});
          QVERIFY(state.snapshot.uwfAvailable);
          QCOMPARE(rig.stateSource->observedUwfCapability(), std::optional{app::UwfCapability::Available});
          QVERIFY(!rig.system->stateSnapshot()->refreshFailure.has_value());
          QCOMPARE(state.snapshot.current.persistDomainSecretKey, std::optional<bool>{true});
          QCOMPARE(state.snapshot.next.persistDomainSecretKey, std::optional<bool>{false});
          QCOMPARE(state.snapshot.current.persistTSCAL, std::optional<bool>{true});
          QCOMPARE(state.snapshot.next.persistTSCAL, std::optional<bool>{false});
          QVERIFY(state.overlayPolicy.current.flags.isFailed());
          QVERIFY(state.overlayPolicy.next.flags.isFailed());
          QVERIFY(state.overlayPolicy.resetPersistentState.isFailed());
          QVERIFY(state.snapshot.runtime.currentOverlayFlags.isUnknown());
          const bool diskCurrent = currentType == core::OverlayType::Disk;
          QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(state.snapshot)),
                   diskCurrent ? core::ConfigurationWriteRestriction::None : core::ConfigurationWriteRestriction::Unknown);
          QCOMPARE(core::registryWriteDisposition(core::configurationModeState(state.snapshot)),
                   diskCurrent ? core::RegistryWriteDisposition::RequiresCommit : core::RegistryWriteDisposition::Unknown);
          QVERIFY(std::ranges::find(rig.host->wmiQueries, std::string{"SELECT * FROM UWF_Volume"}) != rig.host->wmiQueries.end());
          if (!diskCurrent) {
            struct CliEnv final : app::ConsoleEnvironment {
              app::ConsoleVolumeTarget resolveVolume(const std::string&) const override { return {kPrimaryVolumeId, "C:", true}; }
              app::ConsoleFileTarget resolveFile(const std::string& p) const override { return {kPrimaryVolumeId, p}; }
            } cliEnv;
            rig.host->wmiWrites.clear();
            const auto cliResult = app::executeConsoleCommand(
                app::parseUwfmgrArguments({"registry", "add-exclusion", "HKEY_LOCAL_MACHINE\\SOFTWARE\\UnconfirmedRom"}), *rig.system, cliEnv);
            QVERIFY(cliResult.failure.has_value());
            QCOMPARE(cliResult.failure->primary.kind, ErrorKind::Unavailable);
            QCOMPARE(cliResult.exitCode, 1722);
            QCOMPARE(cliResult.effect, Effect::None);
            QVERIFY(rig.host->wmiWrites.empty());

            // Mixed configuration plan (Threshold + Ordinary registry exclusion) must be
            // blocked during planning BEFORE writing Threshold, while standalone Threshold
            // edits still succeed.
            app::ConfigurationReviewInput mixedReview;
            mixedReview.snapshot = state.snapshot;
            mixedReview.policy = state.overlayPolicy;
            mixedReview.changes.settings.setOverlay.warningThresholdMb = 1280;
            mixedReview.changes.settings.addRegistryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\UnconfirmedMixed"};
            QVERIFY_THROWS_EXCEPTION(app::OperationError, (void)app::planApplicationConfiguration(mixedReview));
            auto mixedPlan = app::reviewApplicationConfiguration(mixedReview);
            auto executor = app::ConfigurationExecutor(app::uwfConfigurationRepository(rig.system));
            QVERIFY_THROWS_EXCEPTION(app::OperationError, (void)executor.apply(mixedPlan));
            QCOMPARE(rig.host->warningThreshold, std::uint32_t{1024});
            QVERIFY(rig.host->wmiWrites.empty());

            app::ConfigurationReviewInput thresholdOnlyReview;
            thresholdOnlyReview.snapshot = state.snapshot;
            thresholdOnlyReview.policy = state.overlayPolicy;
            thresholdOnlyReview.changes.settings.setOverlay.warningThresholdMb = 1280;
            const auto thresholdPlan = app::planApplicationConfiguration(thresholdOnlyReview);
            const auto thresholdApply = executor.apply(thresholdPlan);
            QVERIFY2(!thresholdApply.failed(), "Standalone threshold edit must remain allowed when OverlayFlags failed");
            QCOMPARE(rig.host->warningThreshold, std::uint32_t{1280});
          }
          Context commitContext;
          commitContext.refreshScope = RefreshScope::CommitRuntime;
          const auto commitRefresh = rig.system->refreshState(commitContext);
          QVERIFY2(commitRefresh.succeeded(), commitRefresh.failure ? commitRefresh.failure->message.c_str() : "");
        }
      }
      return;
    }

    ThreeBackendRig rig(modes.wmi, modes.csp, modes.native);

    // Every single backend (WMI-only, CSP-only, Native-only) must complete full
    // global state refresh and publish uwfAvailable == true with volumes and usage sampled.
    const auto state = rig.stateSource->readOperation()({});
    QVERIFY(state.snapshot.uwfAvailable);
    QCOMPARE(rig.stateSource->observedUwfCapability(), std::optional{app::UwfCapability::Available});
    const auto facts = rig.system->stateSnapshot();
    QVERIFY(!facts->refreshFailure.has_value());
    QCOMPARE(facts->componentAvailable, std::optional{true});
    QVERIFY(state.snapshot.current.filter.enabled);
    QVERIFY(state.snapshot.next.filter.enabled);
    QCOMPARE(state.snapshot.current.overlay.type, core::OverlayType::Disk);
    QCOMPARE(state.snapshot.current.overlay.maximumSizeMb, std::uint32_t{2048});
    QCOMPARE(state.snapshot.current.overlay.warningThresholdMb, std::uint32_t{1024});
    QCOMPARE(state.snapshot.current.overlay.criticalThresholdMb, std::uint32_t{1536});
    QCOMPARE(state.snapshot.current.volumes.size(), std::size_t{1});
    QCOMPARE(state.snapshot.current.volumes.front().volumeName, std::string(kPrimaryVolumeName));
    QCOMPARE(state.snapshot.current.volumes.front().driveLetter, std::string("C:"));
    QCOMPARE(state.snapshot.current.volumes.front().physicalDriveLetter, std::optional<std::string>{"C:"});
    QCOMPARE(state.snapshot.current.fileExclusions.at(kPrimaryVolumeName), std::vector<std::string>{kSeededFileExclusion});
    QCOMPARE(state.snapshot.current.registryExclusions, std::vector<std::string>{kSeededRegistryExclusion});
    QCOMPARE(state.snapshot.current.persistDomainSecretKey, std::optional<bool>{true});
    QVERIFY(state.overlayUsageSampled);
    QCOMPARE(state.snapshot.runtime.currentConsumptionMb, std::uint32_t{128});
    QCOMPARE(state.snapshot.runtime.availableSpaceMb, std::uint32_t{1920});

    if (active == SoleBackend::Wmi) {
      QCOMPARE(state.snapshot.next.persistDomainSecretKey, std::optional<bool>{false});
      QCOMPARE(state.snapshot.current.persistTSCAL, std::optional<bool>{true});
      QCOMPARE(state.snapshot.next.persistTSCAL, std::optional<bool>{false});
      QVERIFY(state.overlayPolicy.current.flags.isUnsupported());
      QVERIFY(state.overlayPolicy.next.flags.isUnsupported());
      QVERIFY(state.overlayPolicy.resetPersistentState.isUnsupported());
      QVERIFY(state.snapshot.runtime.currentOverlayFlags.isUnsupported());
      // Confirmed Current=Disk proves ROM inactive even when OverlayFlags is unsupported.
      QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(state.snapshot)), core::ConfigurationWriteRestriction::None);
      QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(state.snapshot), core::ConfigurationWrite::Threshold),
               core::ConfigurationWriteRestriction::None);
      QVERIFY(!state.snapshot.current.volumeInventoryComplete);
      QVERIFY(!state.snapshot.next.volumeInventoryComplete);
      QCOMPARE(core::registryWriteDisposition(core::configurationModeState(state.snapshot)), core::RegistryWriteDisposition::RequiresCommit);
      QVERIFY(core::exclusionsBypassWrites(core::evaluateCommitRuntimeMode(core::configurationModeState(state.snapshot).runtime)));
      QVERIFY(std::ranges::find(rig.host->wmiQueries, std::string{"SELECT * FROM UWF_Volume"}) != rig.host->wmiQueries.end());
      QCOMPARE(rig.host->cspSuccessfulReads, std::size_t{0});
      QCOMPARE(rig.host->nativeReadCalls, std::size_t{0});

      // Under Current=RAM (even with Next=Disk), WMI-only cannot rule out hidden ROM.
      rig.host->current.overlayType = static_cast<std::uint32_t>(core::OverlayType::RAM);
      rig.host->next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
      const auto ramState = rig.stateSource->readOperation()({});
      QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(ramState.snapshot)),
               core::ConfigurationWriteRestriction::RomUnverifiable);
      QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(ramState.snapshot), core::ConfigurationWrite::Threshold),
               core::ConfigurationWriteRestriction::None);
      QVERIFY(!core::exclusionsBypassWrites(core::evaluateCommitRuntimeMode(core::configurationModeState(ramState.snapshot).runtime)));
    } else if (active == SoleBackend::Csp) {
      QVERIFY(state.snapshot.current.volumeInventoryComplete);
      QVERIFY(state.snapshot.next.volumeInventoryComplete);
      QCOMPARE(state.snapshot.next.persistDomainSecretKey, std::optional<bool>{});
      QCOMPARE(state.snapshot.current.persistTSCAL, std::optional<bool>{});
      QCOMPARE(state.snapshot.next.persistTSCAL, std::optional<bool>{});
      QVERIFY(state.overlayPolicy.current.flags.isAvailable());
      QCOMPARE(state.overlayPolicy.current.flags.valuePtr()->raw, flags::persistent);
      QVERIFY(state.overlayPolicy.next.flags.isAvailable());
      QCOMPARE(state.overlayPolicy.next.flags.valuePtr()->raw, flags::persistent);
      QVERIFY(state.overlayPolicy.resetPersistentState.isAvailable());
      QCOMPARE(*state.overlayPolicy.resetPersistentState.valuePtr(), std::int64_t{0});
      QCOMPARE(facts->runtime.fullCommit, std::optional<bool>{false});
      QVERIFY(rig.host->cspSuccessfulReads > 0);
      QVERIFY(rig.host->wmiQueries.empty());
      QCOMPARE(rig.host->nativeReadCalls, std::size_t{0});
    } else {
      QCOMPARE(state.snapshot.next.persistDomainSecretKey, std::optional<bool>{false});
      QCOMPARE(state.snapshot.current.persistTSCAL, std::optional<bool>{});
      QCOMPARE(state.snapshot.next.persistTSCAL, std::optional<bool>{});
      QVERIFY(state.overlayPolicy.current.flags.isAvailable());
      QCOMPARE(state.overlayPolicy.current.flags.valuePtr()->raw, flags::persistent);
      QVERIFY(state.overlayPolicy.next.flags.isAvailable());
      QCOMPARE(state.overlayPolicy.next.flags.valuePtr()->raw, flags::persistent);
      QVERIFY(state.overlayPolicy.resetPersistentState.isAvailable());
      QCOMPARE(*state.overlayPolicy.resetPersistentState.valuePtr(), std::int64_t{0});
      QVERIFY(rig.host->nativeReadCalls > 0);
      QVERIFY(rig.host->wmiQueries.empty());
      QCOMPARE(rig.host->cspSuccessfulReads, std::size_t{0});
    }

    Context commitContext;
    commitContext.refreshScope = RefreshScope::CommitRuntime;
    const auto commitRefresh = rig.system->refreshState(commitContext);
    QVERIFY2(commitRefresh.succeeded(), commitRefresh.failure ? commitRefresh.failure->message.c_str() : "");
    const auto runtimeFacts = rig.system->stateSnapshot();
    QVERIFY(!runtimeFacts->refreshFailure.has_value());
    QCOMPARE(runtimeFacts->componentAvailable, std::optional{true});
    QCOMPARE(runtimeFacts->current.filterEnabled, std::optional{true});
    QVERIFY(static_cast<bool>(runtimeFacts->current.volumes));
    QVERIFY(runtimeFacts->current.volumes.find(kPrimaryVolumeId) != nullptr);
    QCOMPARE(runtimeFacts->current.volumes.find(kPrimaryVolumeId)->fileExclusions, std::optional<std::vector<std::string>>{{kSeededFileExclusion}});
  }

  void soleAvailableBackendOperationRoutingMatrix_data() {
    QTest::addColumn<int>("sole");
    QTest::addColumn<int>("peerFailure");

    const std::array backends{std::pair{"wmi-only", SoleBackend::Wmi}, std::pair{"csp-only", SoleBackend::Csp}, std::pair{"native-only", SoleBackend::Native}};
    const std::array peerModes{std::pair{"peers-absent", PeerFailureMode::Absent}, std::pair{"peers-unavailable", PeerFailureMode::Unavailable}};
    for (const auto& [backendName, sole] : backends) {
      for (const auto& [peerName, peerFailure] : peerModes) {
        QTest::addRow("%s/%s", backendName, peerName) << int(sole) << int(peerFailure);
      }
    }
  }

  void soleAvailableBackendOperationRoutingMatrix() {
    QFETCH(int, sole);
    QFETCH(int, peerFailure);
    const auto active = static_cast<SoleBackend>(sole);
    const auto peers = static_cast<PeerFailureMode>(peerFailure);
    if (active == SoleBackend::Native) {
      if constexpr (sizeof(void*) != 8) QSKIP("The Native UWF backend requires the verified x64 ABI");
    }

    const auto modes = tripletFor(active, peers);
    const auto expectedFailure = peers == PeerFailureMode::Absent ? ErrorKind::Unsupported : ErrorKind::Unavailable;

    const auto checkExpectation = [&](const Response& response, const bool shouldSucceed, const char* label) {
      if (shouldSucceed) {
        QVERIFY2(response.succeeded(), (std::string(label) + ": " + (response.failure ? response.failure->message : "")).c_str());
      } else {
        QVERIFY2(response.failure.has_value(), (std::string(label) + ": expected failure").c_str());
        QCOMPARE(response.failure->kind, expectedFailure);
        QCOMPARE(response.effect, Effect::None);
      }
    };

    // Phase 1: Active-session runtime, overlay, servicing, and commit operations.
    {
      ThreeBackendRig rig(modes.wmi, modes.csp, modes.native);
      rig.host->current.servicingEnabled = true;
      rig.system->updateState(completeFacts(*rig.host, true));
      rig.host->resetCounters();

      // Shared reads & writes supported by all three backends.
      const auto filterRead = rig.system->execute(GetBoolean{BooleanProperty::FilterEnabled, Session::Current});
      QVERIFY2(filterRead.succeeded(), filterRead.failure ? filterRead.failure->message.c_str() : "");
      QCOMPARE(std::get<bool>(filterRead.value), true);

      const auto usageRead = rig.system->execute(GetOverlayUsage{});
      QVERIFY2(usageRead.succeeded(), usageRead.failure ? usageRead.failure->message.c_str() : "");
      QCOMPARE(std::get<OverlayUsage>(usageRead.value), (OverlayUsage{128, 1920}));

      const auto warningWrite = rig.system->execute(SetNumber{NumberProperty::WarningThreshold, 1200});
      QVERIFY2(warningWrite.succeeded(), warningWrite.failure ? warningWrite.failure->message.c_str() : "");
      QCOMPARE(warningWrite.effect, Effect::Confirmed);
      QCOMPARE(rig.host->warningThreshold, std::uint32_t{1200});

      const auto addFileExcl = rig.system->execute(EditFileExclusion{kPrimaryVolumeId, "\\Added\\Path.txt", ExclusionAction::Add});
      QVERIFY2(addFileExcl.succeeded(), addFileExcl.failure ? addFileExcl.failure->message.c_str() : "");
      QCOMPARE(addFileExcl.effect, Effect::Confirmed);

      const auto addRegExcl = rig.system->execute(EditRegistryExclusion{"HKEY_LOCAL_MACHINE\\SOFTWARE\\Added", ExclusionAction::Add});
      QVERIFY2(addRegExcl.succeeded(), addRegExcl.failure ? addRegExcl.failure->message.c_str() : "");
      QCOMPARE(addRegExcl.effect, Effect::Confirmed);

      // WMI-only operations: GetOverlayFiles & UpdateWindows.
      const auto overlayFiles = rig.system->execute(GetOverlayFiles{kPrimaryVolumeId});
      checkExpectation(overlayFiles, active == SoleBackend::Wmi, "GetOverlayFiles");
      if (active == SoleBackend::Wmi) QCOMPARE(std::get<std::vector<OverlayFile>>(overlayFiles.value).size(), std::size_t{1});

      const auto updateWindows = rig.system->execute(UpdateWindows{});
      checkExpectation(updateWindows, active == SoleBackend::Wmi, "UpdateWindows");
      if (active == SoleBackend::Wmi) QCOMPARE(std::get<WindowsUpdateOutcome>(updateWindows.value), WindowsUpdateOutcome::Completed);

      // All three sole backends support GetVolumes (WMI as fallback, CSP & Native as primary).
      const auto volumes = rig.system->execute(GetVolumes{Session::Next});
      checkExpectation(volumes, true, "GetVolumes");
      const auto& volumeInventory = std::get<VolumeInventory>(volumes.value);
      QCOMPARE(volumeInventory.complete, active != SoleBackend::Wmi);
      QCOMPARE(volumeInventory.volumes.size(), std::size_t{1});

      // CSP + Native read (unsupported on WMI): OverlayFlags.
      const auto flagsRead = rig.system->execute(GetNumber{NumberProperty::OverlayFlags, Session::Next});
      checkExpectation(flagsRead, active != SoleBackend::Wmi, "GetNumber(OverlayFlags)");
      if (active != SoleBackend::Wmi) QCOMPARE(std::get<std::uint32_t>(flagsRead.value), flags::persistent);

      // WMI + Native operations (unsupported on CSP): CommitFile, CommitRegistry, Power.
      checkExpectation(rig.system->execute(CommitFile{kPrimaryVolumeId, "\\Dirty\\Sample.bin"}), active != SoleBackend::Csp, "CommitFile");
      checkExpectation(rig.system->execute(CommitRegistry{"HKEY_LOCAL_MACHINE\\SOFTWARE\\App", std::string("Key")}), active != SoleBackend::Csp, "CommitRegistry");
      checkExpectation(rig.system->execute(Power{PowerAction::Restart}), active != SoleBackend::Csp, "Power(Restart)");

      // WMI + CSP write (unsupported on Native): SetBoolean(ServicingEnabled).
      // Execute directly on the 3-backend router so the servicing transition's
      // post-write full refresh does not obscure the backend routing verdict.
      const auto servicingWrite = rig.router->execute(SetBoolean{BooleanProperty::ServicingEnabled, true});
      checkExpectation(servicingWrite, active != SoleBackend::Native, "SetBoolean(ServicingEnabled)");
      if (active != SoleBackend::Native) QVERIFY(rig.host->next.servicingEnabled);

      // Verify only the sole available backend performed successful writes.
      QCOMPARE(!rig.host->wmiWrites.empty(), active == SoleBackend::Wmi);
      QCOMPARE(rig.host->cspSuccessfulWrites > 0, active == SoleBackend::Csp);
      QCOMPARE(!rig.host->nativeWrites.empty(), active == SoleBackend::Native);
    }

    // Phase 2: Filter-off operations (CreateSwapfile, RemoveVolume, ResetSettings, FilterEnabled toggle).
    {
      ThreeBackendRig rig(modes.wmi, modes.csp, modes.native);
      MatrixVolume removable;
      removable.driveLetter = "D:";
      removable.protectedVolume = false;
      removable.bindByDriveLetter = true;
      rig.host->next.volumes.emplace(kSecondaryVolumeId, removable);
      rig.host->current.filterEnabled = false;
      rig.host->next.filterEnabled = false;
      rig.system->updateState(completeFacts(*rig.host, false));
      rig.host->resetCounters();

      // Shared filter-off configuration writes work on all three sole backends.
      const auto maxSizeWrite = rig.system->execute(SetNumber{NumberProperty::MaximumOverlaySize, 3072});
      QVERIFY2(maxSizeWrite.succeeded(), maxSizeWrite.failure ? maxSizeWrite.failure->message.c_str() : "");
      QCOMPARE(maxSizeWrite.effect, Effect::Confirmed);
      QCOMPARE(rig.host->next.maximumOverlaySize, std::uint32_t{3072});

      const auto enableFilter = rig.system->execute(SetBoolean{BooleanProperty::FilterEnabled, true});
      QVERIFY2(enableFilter.succeeded(), enableFilter.failure ? enableFilter.failure->message.c_str() : "");
      QCOMPARE(enableFilter.effect, Effect::Confirmed);
      QCOMPARE(rig.host->next.filterEnabled, true);

      // CSP + Native: SetOverlayOption (unsupported on WMI).
      const auto setPassthrough = rig.system->execute(SetOverlayOption{core::OverlayOption::Passthrough, true});
      checkExpectation(setPassthrough, active != SoleBackend::Wmi, "SetOverlayOption(Passthrough)");
      if (active != SoleBackend::Wmi) QCOMPARE(rig.host->next.overlayFlags, flags::persistent | flags::passthrough);

      // Native-only: RemoveVolume (unsupported on WMI & CSP).
      checkExpectation(rig.system->execute(RemoveVolume{kSecondaryVolumeId}), active == SoleBackend::Native, "RemoveVolume");
      if (active == SoleBackend::Native) QVERIFY(!rig.host->next.volumes.contains(kSecondaryVolumeId));

      // CSP + Native: CreateSwapfile (unsupported on WMI). Both CSP-only and
      // Native-only succeed end-to-end including the mandatory post-write global refresh.
      const auto swapfile = rig.system->execute(CreateSwapfile{kPrimaryVolumeId});
      checkExpectation(swapfile, active != SoleBackend::Wmi, "CreateSwapfile");
      if (active != SoleBackend::Wmi) {
        QCOMPARE(swapfile.effect, Effect::Confirmed);
        QCOMPARE(rig.host->next.volumes.at(kPrimaryVolumeId).swapfileSize, std::uint32_t{1});
        QVERIFY(!rig.system->stateSnapshot()->refreshFailure.has_value());
      }

      // WMI + Native: ResetSettings (unsupported on CSP), including post-reset refresh.
      checkExpectation(rig.system->execute(ResetSettings{}), active != SoleBackend::Csp, "ResetSettings");
    }
  }

  void nativeOnlyEndToEndConfigurationAndMaintenanceWorkflow() {
    if constexpr (sizeof(void*) != 8) QSKIP("The Native UWF backend requires the verified x64 ABI");

    // Realistic WMI-less / CSP-unregistered host: WMI missing, CSP transport
    // present but UWF CSP COM class unregistered, Native fully functional.
    ThreeBackendRig rig(WmiMode::Absent, CspMode::AbsentClass, NativeMode::Available);
    MatrixVolume guidOnly;
    guidOnly.driveLetter = {};
    guidOnly.protectedVolume = true;
    guidOnly.bindByDriveLetter = false;
    rig.host->current.volumes.emplace(kGuidOnlyVolumeId, guidOnly);
    rig.host->next.volumes.emplace(kGuidOnlyVolumeId, guidOnly);

    // Step 1: Configure while Current UWF is disabled (including MaximumOverlaySize
    // and Disk Passthrough policy) through UwfConfigurationRepository.
    rig.host->current.filterEnabled = false;
    rig.host->next.filterEnabled = false;
    const auto initial = rig.stateSource->readOperation()({});
    QVERIFY(initial.snapshot.uwfAvailable);
    QCOMPARE(initial.snapshot.current.persistTSCAL, std::optional<bool>{});
    QCOMPARE(initial.snapshot.next.overlay.maximumSizeMb, std::uint32_t{2048});

    const auto configRepo = app::uwfConfigurationRepository(rig.system);
    app::OverlayPolicyDelta policyDelta;
    policyDelta.passthrough = true;
    const auto policyResult = configRepo->applyOverlayPolicy(policyDelta, initial.overlayPolicy);
    QVERIFY2(!policyResult.failed(), "Overlay policy apply should succeed end-to-end with Native as sole backend");

    app::ConfigurationSettingsPhase settingsPhase;
    settingsPhase.settings.setFilterEnabled = true;
    settingsPhase.settings.setOverlay.maximumSizeMb = 3072;
    settingsPhase.settings.addFileExclusions[kPrimaryVolumeName] = {"\\Applied\\Data.bin"};
    settingsPhase.settings.addRegistryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\Applied"};
    const auto settingsResult = configRepo->prepareSettings(settingsPhase, initial.snapshot.next.volumes)();
    QVERIFY2(!settingsResult.failed(), "Settings apply should succeed end-to-end with Native as sole backend");

    // Re-read full application state and verify every mutation persisted via Native.
    const auto refreshed = rig.stateSource->readOperation()({});
    QVERIFY(refreshed.snapshot.uwfAvailable);
    QCOMPARE(refreshed.snapshot.next.filter.enabled, true);
    QCOMPARE(refreshed.snapshot.next.overlay.maximumSizeMb, std::uint32_t{3072});
    const auto& nextFiles = refreshed.snapshot.next.fileExclusions.at(kPrimaryVolumeName);
    QVERIFY(std::ranges::find(nextFiles, std::string{"\\Applied\\Data.bin"}) != nextFiles.end());
    QVERIFY(std::ranges::find(refreshed.snapshot.next.registryExclusions, std::string{"HKEY_LOCAL_MACHINE\\SOFTWARE\\Applied"}) !=
            refreshed.snapshot.next.registryExclusions.end());
    QVERIFY(refreshed.overlayPolicy.next.flags.isAvailable());
    QCOMPARE(refreshed.overlayPolicy.next.flags.valuePtr()->raw, flags::persistent | flags::passthrough);

    // Step 2: Simulate reboot into the active protected session and verify
    // UwfMaintenanceRepository commits files and registry values via Native,
    // while GUID-only file deletion cleanly reports Unsupported without WMI.
    rig.host->current = rig.host->next;
    const auto activeState = rig.stateSource->readOperation()({});
    QVERIFY(activeState.snapshot.uwfAvailable);
    QVERIFY(activeState.snapshot.current.filter.enabled);
    const auto maintenance = app::uwfMaintenanceRepository(rig.system);
    const auto targets = maintenance->prepareVolumeTargets();
    const auto primaryTarget = std::ranges::find_if(
        targets, [](const auto& target) { return target && parseVolumeId(target->volume().volumeName) == std::optional<std::string>{kPrimaryVolumeId}; });
    QVERIFY(primaryTarget != targets.end());
    (*primaryTarget)->commitFile("\\Dirty\\Report.txt");
    (*primaryTarget)->commitFileDeletion("\\Dirty\\Obsolete.txt");
    const auto registryTarget = maintenance->prepareRegistryMaintenance();
    registryTarget->commit("HKEY_LOCAL_MACHINE\\SOFTWARE\\App", "Setting");
    registryTarget->commitDeletion("HKEY_LOCAL_MACHINE\\SOFTWARE\\App", std::string("OldSetting"));

    const auto guidTarget = std::ranges::find_if(
        targets, [](const auto& target) { return target && parseVolumeId(target->volume().volumeName) == std::optional<std::string>{kGuidOnlyVolumeId}; });
    QVERIFY(guidTarget != targets.end());
    bool guidDeletionRejected = false;
    try {
      (*guidTarget)->commitFileDeletion("\\Dirty\\GuidOnly.txt");
    } catch (const app::OperationError& error) {
      guidDeletionRejected = error.failureKind() == app::OperationFailureKind::Unsupported;
    }
    QVERIFY2(guidDeletionRejected, "GUID-only CommitFileDeletion must report Unsupported when only Native is available");

    QVERIFY(rig.host->wmiQueries.empty());
    QVERIFY(rig.host->wmiWrites.empty());
    QCOMPARE(rig.host->cspSuccessfulReads, std::size_t{0});
    QCOMPARE(rig.host->cspSuccessfulWrites, std::size_t{0});
    QVERIFY(!rig.host->nativeWrites.empty());
  }

  void allFifteenBackendPermutationsMatrix_data() {
    QTest::addColumn<QList<int>>("order");

    const auto nameOf = [](const SoleBackend backend) -> std::string {
      switch (backend) {
        case SoleBackend::Wmi:
          return "WMI";
        case SoleBackend::Csp:
          return "CSP";
        case SoleBackend::Native:
          return "Native";
      }
      return {};
    };
    const auto addOrder = [&](const std::vector<SoleBackend>& sequence) {
      QList<int> list;
      std::string label;
      for (const auto backend : sequence) {
        if (!label.empty()) label += "->";
        label += nameOf(backend);
        list.push_back(static_cast<int>(backend));
      }
      QTest::addRow("%s", label.c_str()) << list;
    };

    const std::array all{SoleBackend::Wmi, SoleBackend::Csp, SoleBackend::Native};
    // A(3,1) = 3
    for (const auto a : all) addOrder({a});
    // A(3,2) = 6
    for (const auto a : all)
      for (const auto b : all)
        if (a != b) addOrder({a, b});
    // A(3,3) = 6
    for (const auto a : all)
      for (const auto b : all)
        for (const auto c : all)
          if (a != b && b != c && a != c) addOrder({a, b, c});
  }

  void allFifteenBackendPermutationsMatrix() {
    QFETCH(QList<int>, order);
    std::vector<SoleBackend> sequence;
    sequence.reserve(static_cast<std::size_t>(order.size()));
    for (const int item : order) sequence.push_back(static_cast<SoleBackend>(item));
    const auto contains = [&](const SoleBackend kind) { return std::ranges::find(sequence, kind) != sequence.end(); };
    const bool hasWmi = contains(SoleBackend::Wmi);
    const bool hasCsp = contains(SoleBackend::Csp);
    const bool hasNative = contains(SoleBackend::Native);
    if (hasNative) {
      if constexpr (sizeof(void*) != 8) QSKIP("The Native UWF backend requires the verified x64 ABI");
    }

    // 1. Every permutation must complete full refresh and CommitRuntime refresh.
    {
      ThreeBackendRig rig(sequence);
      const auto state = rig.stateSource->readOperation()({});
      QVERIFY(state.snapshot.uwfAvailable);
      QCOMPARE(rig.stateSource->observedUwfCapability(), std::optional{app::UwfCapability::Available});
      const auto facts = rig.system->stateSnapshot();
      QVERIFY(!facts->refreshFailure.has_value());
      QCOMPARE(state.snapshot.current.volumes.size(), std::size_t{1});
      QCOMPARE(state.snapshot.next.volumes.size(), std::size_t{1});
      QVERIFY(state.overlayUsageSampled);
      QCOMPARE(state.snapshot.runtime.currentConsumptionMb, std::uint32_t{128});
      QCOMPARE(state.snapshot.runtime.availableSpaceMb, std::uint32_t{1920});
      QCOMPARE(state.snapshot.current.persistDomainSecretKey, std::optional<bool>{true});
      QCOMPARE(state.snapshot.next.persistDomainSecretKey, (hasWmi || hasNative) ? std::optional<bool>{false} : std::optional<bool>{});
      QCOMPARE(state.snapshot.current.persistTSCAL, hasWmi ? std::optional<bool>{true} : std::optional<bool>{});
      QCOMPARE(state.snapshot.next.persistTSCAL, hasWmi ? std::optional<bool>{false} : std::optional<bool>{});
      QCOMPARE(state.overlayPolicy.current.flags.isAvailable(), hasCsp || hasNative);
      QCOMPARE(state.overlayPolicy.current.flags.isUnsupported(), !hasCsp && !hasNative);
      // Current=Disk proves ROM inactive across every permutation (including WMI-only).
      QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(state.snapshot)), core::ConfigurationWriteRestriction::None);
      QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(state.snapshot), core::ConfigurationWrite::Threshold),
               core::ConfigurationWriteRestriction::None);
      QCOMPARE(state.snapshot.current.volumeInventoryComplete, hasCsp || hasNative);
      QCOMPARE(state.snapshot.next.volumeInventoryComplete, hasCsp || hasNative);
      QCOMPARE(core::registryWriteDisposition(core::configurationModeState(state.snapshot)), core::RegistryWriteDisposition::RequiresCommit);
      QVERIFY(core::exclusionsBypassWrites(core::evaluateCommitRuntimeMode(core::configurationModeState(state.snapshot).runtime)));
      if (!hasCsp && !hasNative) {
        rig.host->current.overlayType = static_cast<std::uint32_t>(core::OverlayType::RAM);
        const auto ramState = rig.stateSource->readOperation()({});
        QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(ramState.snapshot)),
                 core::ConfigurationWriteRestriction::RomUnverifiable);
        QVERIFY(!core::exclusionsBypassWrites(core::evaluateCommitRuntimeMode(core::configurationModeState(ramState.snapshot).runtime)));
        rig.host->current.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
      }

      // Verify GetVolumes routes to the first primary backend (CSP or Native) whenever
      // either is present, and falls back to WMI only when [WMI] is alone.
      rig.host->resetCounters();
      const auto volumeQuery = rig.router->execute(GetVolumes{Session::Current});
      QVERIFY2(volumeQuery.succeeded(), volumeQuery.failure ? volumeQuery.failure->message.c_str() : "");
      const auto& queriedInventory = std::get<VolumeInventory>(volumeQuery.value);
      QCOMPARE(queriedInventory.volumes.size(), std::size_t{1});
      QCOMPARE(queriedInventory.complete, hasCsp || hasNative);
      const auto expectedVolumeBackend = [&] {
        for (const auto backend : sequence)
          if (backend != SoleBackend::Wmi) return backend;
        return SoleBackend::Wmi;
      }();
      QCOMPARE(!rig.host->wmiQueries.empty(), expectedVolumeBackend == SoleBackend::Wmi);
      QCOMPARE(rig.host->wmiClassProbes > 0, expectedVolumeBackend == SoleBackend::Wmi);
      QCOMPARE(rig.host->cspSuccessfulReads > 0, expectedVolumeBackend == SoleBackend::Csp);
      QCOMPARE(rig.host->nativeReadCalls > 0, expectedVolumeBackend == SoleBackend::Native);

      Context commitContext;
      commitContext.refreshScope = RefreshScope::CommitRuntime;
      const auto commitRefresh = rig.system->refreshState(commitContext);
      QVERIFY2(commitRefresh.succeeded(), commitRefresh.failure ? commitRefresh.failure->message.c_str() : "");
    }

    // 2. Verify capability union equals the exact union of backends in this permutation
    // against genuinely refreshed state facts (only adding VolumeRepository physical
    // drive/view facts, never overriding UWF session or overlay-flag facts).
    {
      ThreeBackendRig rig(sequence);
      rig.host->current.servicingEnabled = true;
      const auto refreshed = rig.system->refreshState();
      QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");
      auto facts = rig.system->state();
      facts.targets[kPrimaryVolumeId].physicalDriveLetters = std::vector<std::string>{"C:"};
      facts.targets[kPrimaryVolumeId].persistentFileViewReady = true;
      rig.system->updateState(std::move(facts));

      const auto expectSupport = [](const Response& response, const bool expected, const char* label) {
        if (expected) {
          QVERIFY2(response.succeeded(), (std::string(label) + ": " + (response.failure ? response.failure->message : "")).c_str());
        } else {
          QVERIFY2(response.failure.has_value(), (std::string(label) + ": expected Unsupported").c_str());
          QCOMPARE(response.failure->kind, ErrorKind::Unsupported);
          QCOMPARE(response.effect, Effect::None);
        }
      };

      expectSupport(rig.system->execute(GetOverlayFiles{kPrimaryVolumeId}), hasWmi, "GetOverlayFiles");
      expectSupport(rig.system->execute(UpdateWindows{}), hasWmi, "UpdateWindows");
      expectSupport(rig.system->execute(GetBoolean{BooleanProperty::PersistTscal, Session::Current}), hasWmi, "GetBoolean(PersistTscal)");
      expectSupport(rig.system->execute(GetNumber{NumberProperty::OverlayFlags, Session::Next}), hasCsp || hasNative, "GetNumber(OverlayFlags)");
      expectSupport(rig.system->execute(GetBoolean{BooleanProperty::OverlayCommit}), hasCsp || hasNative, "GetBoolean(OverlayCommit)");
      expectSupport(rig.system->execute(GetBoolean{BooleanProperty::PersistDomainSecretKey, Session::Next}), hasWmi || hasNative,
                    "GetBoolean(Next.PersistDomainSecretKey)");
      expectSupport(rig.system->execute(CommitFile{kPrimaryVolumeId, "\\Dirty\\Sample.bin"}), hasWmi || hasNative, "CommitFile");
      expectSupport(rig.system->execute(Power{PowerAction::Restart}), hasWmi || hasNative, "Power(Restart)");
      expectSupport(rig.router->execute(SetBoolean{BooleanProperty::ServicingEnabled, true}), hasWmi || hasCsp, "SetBoolean(ServicingEnabled)");
    }

    {
      ThreeBackendRig rig(sequence);
      MatrixVolume removable;
      removable.driveLetter = "D:";
      removable.protectedVolume = false;
      removable.bindByDriveLetter = true;
      rig.host->next.volumes.emplace(kSecondaryVolumeId, removable);
      rig.host->current.filterEnabled = false;
      rig.host->next.filterEnabled = false;
      const auto refreshed = rig.system->refreshState();
      QVERIFY2(refreshed.succeeded(), refreshed.failure ? refreshed.failure->message.c_str() : "");

      const auto swapfile = rig.system->execute(CreateSwapfile{kPrimaryVolumeId});
      if (hasCsp || hasNative) {
        QVERIFY2(swapfile.succeeded(), swapfile.failure ? swapfile.failure->message.c_str() : "");
        QVERIFY(!rig.system->stateSnapshot()->refreshFailure.has_value());
      } else {
        QVERIFY(swapfile.failure.has_value());
        QCOMPARE(swapfile.failure->kind, ErrorKind::Unsupported);
      }

      const auto removed = rig.system->execute(RemoveVolume{kSecondaryVolumeId});
      if (hasNative) {
        QVERIFY2(removed.succeeded(), removed.failure ? removed.failure->message.c_str() : "");
      } else {
        QVERIFY(removed.failure.has_value());
        QCOMPARE(removed.failure->kind, ErrorKind::Unsupported);
      }

      const auto reset = rig.system->execute(ResetSettings{});
      if (hasWmi || hasNative) {
        QVERIFY2(reset.succeeded(), reset.failure ? reset.failure->message.c_str() : "");
      } else {
        QVERIFY(reset.failure.has_value());
        QCOMPARE(reset.failure->kind, ErrorKind::Unsupported);
      }
    }
  }

  void wmiOnlyEndToEndConfigurationAndMaintenanceWorkflow() {
    // Realistic WMI-only host: WMI available, CSP unregistered, Native absent.
    ThreeBackendRig rig(WmiMode::Available, CspMode::AbsentClass, NativeMode::Absent);

    // Step 1: Configure while Current UWF is disabled through UwfConfigurationRepository.
    rig.host->current.filterEnabled = false;
    rig.host->next.filterEnabled = false;
    const auto initial = rig.stateSource->readOperation()({});
    QVERIFY(initial.snapshot.uwfAvailable);
    QVERIFY(initial.overlayPolicy.current.flags.isUnsupported());
    QVERIFY(initial.snapshot.runtime.currentOverlayFlags.isUnsupported());
    QCOMPARE(initial.snapshot.current.persistDomainSecretKey, std::optional<bool>{true});
    QCOMPARE(initial.snapshot.next.persistDomainSecretKey, std::optional<bool>{false});
    QCOMPARE(initial.snapshot.current.persistTSCAL, std::optional<bool>{true});
    QCOMPARE(initial.snapshot.next.persistTSCAL, std::optional<bool>{false});

    const auto configRepo = app::uwfConfigurationRepository(rig.system);
    const auto unsupportedFlags = rig.system->execute(SetOverlayOption{core::OverlayOption::Passthrough, true});
    QVERIFY(unsupportedFlags.failure.has_value());
    QCOMPARE(unsupportedFlags.failure->kind, ErrorKind::Unsupported);

    // Full GUI planning + execution path for OverlayType transitions on WMI-only:
    // Disk -> RAM succeeds across consecutive publishedOperation() calls (including
    // after offline Disk FilterEnabled), while RAM -> Disk stays fail-closed with
    // FlagsUnavailable because Next.OverlayFlags cannot confirm Read-Only Media is
    // off. Failed flags, Reset=Clear conflict, and review-to-execute Unsupported ->
    // Available drift must also stay fail-closed.
    {
      app::ConfigurationExecutor executor(configRepo);
      const auto runDiskToRam = [&] {
        const auto observed = rig.stateSource->publishedOperation()({});
        QVERIFY(observed.overlayPolicy.next.flags.isUnsupported());
        app::ConfigurationReviewInput reviewInput;
        reviewInput.changes.settings.setOverlay.type = core::OverlayType::RAM;
        reviewInput.snapshot = observed.snapshot;
        reviewInput.policy = observed.overlayPolicy;
        const auto plan = app::reviewApplicationConfiguration(std::move(reviewInput));
        QVERIFY(app::validateOverlayPolicyPlan(plan).valid());
        const auto phases = app::configurationPhases(plan);
        QVERIFY(!phases.empty());
        const auto result = executor.prepareApply(plan)();
        QVERIFY2(!result.failed(), "Disk -> RAM switch must succeed through ConfigurationExecutor on WMI-only");
        QCOMPARE(rig.host->next.overlayType, static_cast<std::uint32_t>(core::OverlayType::RAM));
      };
      const auto verifyRamToDiskBlocked = [&] {
        const auto observed = rig.stateSource->publishedOperation()({});
        QVERIFY(observed.overlayPolicy.next.flags.isUnsupported());
        app::ConfigurationReviewInput reviewInput;
        reviewInput.changes.settings.setOverlay.type = core::OverlayType::Disk;
        reviewInput.snapshot = observed.snapshot;
        reviewInput.policy = observed.overlayPolicy;
        const auto plan = app::reviewApplicationConfiguration(std::move(reviewInput));
        const auto validation = app::validateOverlayPolicyPlan(plan);
        QVERIFY(!validation.valid());
        QCOMPARE(validation.conflicts.front().issue, app::OverlayPolicyIssue::FlagsUnavailable);
        bool threw = false;
        try {
          (void)app::configurationPhases(plan);
        } catch (const app::OverlayPolicyError&) {
          threw = true;
        }
        QVERIFY(threw);
        QCOMPARE(rig.host->next.overlayType, static_cast<std::uint32_t>(core::OverlayType::RAM));
      };
      runDiskToRam();
      verifyRamToDiskBlocked();
      // Restore Disk baseline on the fake host and verify offline Disk FilterEnabled
      // also preserves Disk -> RAM while still blocking RAM -> Disk.
      rig.host->next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
      QVERIFY(rig.system->refreshState().succeeded());
      const auto toggled = rig.system->execute(SetBoolean{BooleanProperty::FilterEnabled, true});
      QVERIFY2(toggled.succeeded(), toggled.failure ? toggled.failure->message.c_str() : "");
      runDiskToRam();
      verifyRamToDiskBlocked();
      rig.host->next.overlayType = static_cast<std::uint32_t>(core::OverlayType::Disk);
      QVERIFY(rig.system->refreshState().succeeded());
      QVERIFY(rig.system->execute(SetBoolean{BooleanProperty::FilterEnabled, false}).succeeded());

      // Failed (not Unsupported) Next.OverlayFlags must still reject OverlayType transitions.
      const auto observed = rig.stateSource->publishedOperation()({});
      auto failedPolicy = observed.overlayPolicy;
      failedPolicy.next.flags = app::PolicyObservation<app::OverlayFlags>::failed({.message = "rpc error"});
      app::ConfigurationReviewInput failedInput;
      failedInput.changes.settings.setOverlay.type = core::OverlayType::RAM;
      failedInput.snapshot = observed.snapshot;
      failedInput.policy = std::move(failedPolicy);
      const auto failedPlan = app::reviewApplicationConfiguration(std::move(failedInput));
      const auto failedValidation = app::validateOverlayPolicyPlan(failedPlan);
      QVERIFY(!failedValidation.valid());
      QCOMPARE(failedValidation.conflicts.front().issue, app::OverlayPolicyIssue::FlagsUnavailable);

      // Scheduled Clear reset with Unsupported flags still blocks Disk -> RAM via clearRequiresNextPersistence.
      auto clearPolicy = observed.overlayPolicy;
      clearPolicy.resetPersistentState = app::PolicyObservation<std::int64_t>::available(static_cast<std::int64_t>(app::PersistentReset::Clear));
      app::ConfigurationReviewInput clearInput;
      clearInput.changes.settings.setOverlay.type = core::OverlayType::RAM;
      clearInput.snapshot = observed.snapshot;
      clearInput.policy = std::move(clearPolicy);
      const auto clearPlan = app::reviewApplicationConfiguration(std::move(clearInput));
      const auto clearValidation = app::validateOverlayPolicyPlan(clearPlan);
      QVERIFY(!clearValidation.valid());
      QCOMPARE(clearValidation.conflicts.front().issue, app::OverlayPolicyIssue::FlagsUnavailable);

      // Drift from Unsupported (at review) to Available (at execute) must reject with Conflict.
      app::ConfigurationReviewInput driftInput;
      driftInput.changes.settings.setOverlay.type = core::OverlayType::RAM;
      driftInput.snapshot = observed.snapshot;
      driftInput.policy = observed.overlayPolicy;
      const auto driftPlan = app::reviewApplicationConfiguration(std::move(driftInput));
      const auto driftApply = executor.prepareApply(driftPlan);
      auto driftedFacts = rig.system->state();
      driftedFacts.next.overlayFlags = ObservedBitFacts::known(flags::persistent);
      rig.system->updateState(std::move(driftedFacts));
      const auto driftResult = driftApply();
      QVERIFY(driftResult.failed());
      QCOMPARE(rig.host->next.overlayType, static_cast<std::uint32_t>(core::OverlayType::Disk));
      QVERIFY(rig.system->refreshState().succeeded());
    }

    app::ConfigurationSettingsPhase settingsPhase;
    settingsPhase.settings.setFilterEnabled = true;
    settingsPhase.settings.setOverlay.maximumSizeMb = 3072;
    settingsPhase.settings.addFileExclusions[kPrimaryVolumeName] = {"\\WmiApplied\\Data.bin"};
    settingsPhase.settings.addRegistryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\WmiApplied"};
    settingsPhase.settings.setPersistDomainSecretKey = true;
    settingsPhase.settings.setPersistTSCAL = true;
    const auto settingsResult = configRepo->prepareSettings(settingsPhase, initial.snapshot.next.volumes)();
    QVERIFY2(!settingsResult.failed(), "Settings apply should succeed end-to-end with WMI as sole backend");

    const auto refreshed = rig.stateSource->readOperation()({});
    QVERIFY(refreshed.snapshot.uwfAvailable);
    QCOMPARE(refreshed.snapshot.next.filter.enabled, true);
    QCOMPARE(refreshed.snapshot.next.overlay.maximumSizeMb, std::uint32_t{3072});
    QCOMPARE(refreshed.snapshot.next.persistDomainSecretKey, std::optional<bool>{true});
    QCOMPARE(refreshed.snapshot.next.persistTSCAL, std::optional<bool>{true});
    const auto& nextWmiFiles = refreshed.snapshot.next.fileExclusions.at(kPrimaryVolumeName);
    QVERIFY(std::ranges::find(nextWmiFiles, std::string{"\\WmiApplied\\Data.bin"}) != nextWmiFiles.end());
    QVERIFY(std::ranges::find(refreshed.snapshot.next.registryExclusions, std::string{"HKEY_LOCAL_MACHINE\\SOFTWARE\\WmiApplied"}) !=
            refreshed.snapshot.next.registryExclusions.end());

    // Step 2a: Simulate reboot into active protected Disk session (C: protected).
    // Confirmed Current=Disk proves ROM is inactive, so ordinary edits remain enabled.
    rig.host->current = rig.host->next;
    {
      const auto diskActiveState = rig.stateSource->readOperation()({});
      QVERIFY(diskActiveState.snapshot.uwfAvailable);
      QCOMPARE(diskActiveState.snapshot.current.overlay.type, core::OverlayType::Disk);
      QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(diskActiveState.snapshot)), core::ConfigurationWriteRestriction::None);
      app::VolumeConfigurationEditor diskEditor(diskActiveState.volumes.front(), true);
      diskEditor.setEditingAllowed(true);
      diskEditor.applySnapshot(diskActiveState.snapshot);
      QVERIFY(diskEditor.editingAllowed());
      QCOMPARE(diskEditor.commitEligibility(true).runtimeMode, core::CommitRuntimeMode::Normal);
    }

    // Step 2b: Active protected RAM session (while Next remains Disk) cannot rule out
    // hidden ROM on WMI-only, so ordinary SYSTEM-hive edits stay blocked (RomUnverifiable)
    // while driver-committed thresholds, filter disable, explicit file/registry commits &
    // deletions, and GetOverlayFiles all succeed via WMI.
    rig.host->current.overlayType = static_cast<std::uint32_t>(core::OverlayType::RAM);
    const auto activeState = rig.stateSource->readOperation()({});
    QVERIFY(activeState.snapshot.uwfAvailable);
    QVERIFY(activeState.snapshot.current.filter.enabled);
    QVERIFY(activeState.snapshot.runtime.currentOverlayFlags.isUnsupported());
    QVERIFY(!activeState.snapshot.current.volumeInventoryComplete);
    QVERIFY(!activeState.snapshot.next.volumeInventoryComplete);
    QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(activeState.snapshot)), core::ConfigurationWriteRestriction::RomUnverifiable);
    QCOMPARE(core::configurationWriteRestriction(core::configurationModeState(activeState.snapshot), core::ConfigurationWrite::Threshold),
             core::ConfigurationWriteRestriction::None);
    QCOMPARE(core::registryWriteDisposition(core::configurationModeState(activeState.snapshot)), core::RegistryWriteDisposition::RequiresCommit);

    app::VolumeConfigurationEditor editor(activeState.volumes.front(), true);
    editor.setEditingAllowed(true);
    editor.applySnapshot(activeState.snapshot);
    QVERIFY(!editor.editingAllowed());
    QVERIFY(!editor.protectionEditingAllowed());
    QVERIFY(editor.maintenanceEditingAllowed());
    const auto eligibility = editor.commitEligibility(true);
    QCOMPARE(eligibility.runtimeMode, core::CommitRuntimeMode::OverlayFlagsUnsupported);
    QVERIFY(eligibility.files);
    QVERIFY(eligibility.registry);
    QVERIFY(eligibility.registryDeletion);
    QVERIFY(eligibility.overlay);

    // Threshold edits still succeed on active protected WMI-only host, whereas ordinary
    // SYSTEM-hive writes are rejected at both planning and Uwf admission with zero WMI writes.
    app::ConfigurationSettingsPhase thresholdEdit;
    thresholdEdit.settings.setOverlay.warningThresholdMb = 1280;
    const auto thresholdResult = configRepo->prepareSettings(thresholdEdit, activeState.snapshot.next.volumes)();
    QVERIFY2(!thresholdResult.failed(), "Threshold edits while protected should succeed on WMI-only");
    QCOMPARE(rig.host->warningThreshold, std::uint32_t{1280});

    rig.host->wmiWrites.clear();
    {
      app::ConfigurationReviewInput ordinaryReview;
      ordinaryReview.snapshot = activeState.snapshot;
      ordinaryReview.policy = activeState.overlayPolicy;
      ordinaryReview.changes.settings.addRegistryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\WmiBlockedOrdinary"};
      QVERIFY_THROWS_EXCEPTION(app::OperationError, (void)app::planApplicationConfiguration(ordinaryReview));
      const auto directRejected = rig.system->execute(EditRegistryExclusion{"HKEY_LOCAL_MACHINE\\SOFTWARE\\WmiBlockedOrdinary", ExclusionAction::Add});
      QVERIFY(directRejected.failure.has_value());
      QCOMPARE(directRejected.failure->kind, ErrorKind::AccessDenied);
      QVERIFY(rig.host->wmiWrites.empty());
    }
    // Partial WMI volume inventory refuses target snapshot export while leaving explicit pending changes exportable.
    {
      app::ConfigurationReviewInput filterDisableReview;
      filterDisableReview.snapshot = activeState.snapshot;
      filterDisableReview.policy = activeState.overlayPolicy;
      filterDisableReview.changes.settings.setFilterEnabled = false;
      const auto plan = app::planApplicationConfiguration(filterDisableReview);
      const auto changesScript = app::configurationChangeScript(plan);
      QVERIFY(changesScript.exportSupported);
      QCOMPARE(changesScript.commands.size(), std::size_t{1});
      const auto targetScript = app::configurationTargetScript(plan);
      QVERIFY(!targetScript.exportSupported);
      QVERIFY(targetScript.commands.empty());
      QVERIFY(std::ranges::any_of(targetScript.omissions,
                                  [](const auto& o) { return o.kind == app::ConfigurationScriptOmissionKind::IncompleteVolumeInventory; }));
    }
    // Clearing File Staging under RomUnverifiable when kFileStagingRegistryRoot exists in Next
    // (but not Current) must NOT auto-synthesize RemoveRegistryExclusion and must stay plannable.
    {
      app::ConfigurationReviewInput clearStagingReview;
      clearStagingReview.snapshot = activeState.snapshot;
      clearStagingReview.snapshot.next.registryExclusions.push_back(std::string(app::kFileStagingRegistryRoot));
      clearStagingReview.policy = activeState.overlayPolicy;
      clearStagingReview.staging = app::FileStagingChanges{
          .before = {{app::FileStagingKind::File, QStringLiteral("C:\\App\\Data.ini")}}, .after = {}, .persistencePending = false};
      const auto clearPlan = app::planApplicationConfiguration(clearStagingReview);
      QVERIFY(clearPlan.changes.removeRegistryExclusions.empty());
      QVERIFY(clearPlan.hasStagingChanges());
    }

    const auto maintenance = app::uwfMaintenanceRepository(rig.system);
    const auto targets = maintenance->prepareVolumeTargets();
    QCOMPARE(targets.size(), std::size_t{1});
    rig.host->wmiWrites.clear();
    targets.front()->commitFile("\\Dirty\\Report.txt");
    targets.front()->commitFileDeletion("\\Dirty\\Obsolete.txt");
    const auto registryTarget = maintenance->prepareRegistryMaintenance();
    registryTarget->commit("HKEY_LOCAL_MACHINE\\SOFTWARE\\App", "Setting");
    registryTarget->commitDeletion("HKEY_LOCAL_MACHINE\\SOFTWARE\\App", std::string("OldSetting"));
    QCOMPARE(rig.host->wmiWrites, (std::vector<std::string>{
                                      std::string("vol-current-") + kPrimaryVolumeId + "::CommitFile",
                                      std::string("vol-current-") + kPrimaryVolumeId + "::CommitFileDeletion",
                                      "registry-current::CommitRegistry",
                                      "registry-current::CommitRegistryDeletion",
                                  }));

    const auto overlayFiles = app::loadUwfOverlayFiles(*rig.system, QString::fromLatin1(kPrimaryVolumeName), {});
    QCOMPARE(overlayFiles.size(), 1);
    QCOMPARE(overlayFiles.front().rawName, QStringLiteral("\\Dirty\\Sample.bin"));

    const auto unsupportedFlagsRead = rig.system->execute(GetNumber{NumberProperty::OverlayFlags, Session::Next});
    QVERIFY(unsupportedFlagsRead.failure.has_value());
    QCOMPARE(unsupportedFlagsRead.failure->kind, ErrorKind::Unsupported);
    const auto unsupportedFullCommit = rig.system->execute(SetBoolean{BooleanProperty::OverlayCommit, true});
    QVERIFY(unsupportedFullCommit.failure.has_value());
    QCOMPARE(unsupportedFullCommit.failure->kind, ErrorKind::Unsupported);

    // Under WMI-only FullCommit (observed via control-device romDisposition bit),
    // individual file/registry commits are refused without dispatching writes, while
    // direct registry deletion dispatches cleanly.
    rig.host->romDisposition = core::RomDispositionFlags::FullCommit;
    QVERIFY(rig.system->refreshState().succeeded());
    rig.host->wmiWrites.clear();
    QVERIFY_THROWS_EXCEPTION(app::OperationError, targets.front()->commitFile("\\Dirty\\Report.txt"));
    QVERIFY_THROWS_EXCEPTION(app::OperationError, registryTarget->commit("HKEY_LOCAL_MACHINE\\SOFTWARE\\App", "Setting"));
    QVERIFY(rig.host->wmiWrites.empty());
    registryTarget->commitDeletion("HKEY_LOCAL_MACHINE\\SOFTWARE\\App", std::string("OldSetting"));
    QCOMPARE(rig.host->wmiWrites, std::vector<std::string>{"registry-current::CommitRegistryDeletion"});
    rig.host->romDisposition = 0;
    QVERIFY(rig.system->refreshState().succeeded());

    // CLI read-only reports succeed (exit code 0) on WMI-only, rendering unsupported
    // optional fields as "Not supported" without counting them as failed reads.
    const auto findFieldValue = [](const auto& self, const std::vector<app::ConsoleSection>& sections, const std::string& fieldName) -> std::optional<std::string> {
      for (const auto& section : sections) {
        for (const auto& field : section.fields)
          if (field.name == fieldName && !field.failure) return field.value;
        if (const auto nested = self(self, section.children, fieldName)) return nested;
      }
      return std::nullopt;
    };
    struct MatrixConsoleEnv final : app::ConsoleEnvironment {
      app::ConsoleVolumeTarget resolveVolume(const std::string&) const override { return {kPrimaryVolumeId, "C:", true}; }
      app::ConsoleFileTarget resolveFile(const std::string& p) const override { return {kPrimaryVolumeId, p}; }
    } consoleEnv;
    const auto fullCli = app::executeConsoleCommand(app::parseUwfmgrArguments({"get-config"}), *rig.system, consoleEnv);
    QVERIFY2(!fullCli.failure, fullCli.failure ? fullCli.failure->primary.message.c_str() : "");
    QCOMPARE(fullCli.exitCode, 0);
    QVERIFY(fullCli.reads.succeeded > 0);
    QCOMPARE(fullCli.reads.failed, std::size_t{0});
    QCOMPARE(findFieldValue(findFieldValue, fullCli.sections, "Full commit"), std::optional<std::string>{"Not supported"});
    QCOMPARE(findFieldValue(findFieldValue, fullCli.sections, "Overlay options"), std::optional<std::string>{"Not supported"});
    QCOMPARE(findFieldValue(findFieldValue, fullCli.sections, "Swapfile host"), std::optional<std::string>{"Not supported"});

    const auto overlayCli = app::executeConsoleCommand(app::parseUwfmgrArguments({"overlay", "get-config"}), *rig.system, consoleEnv);
    QVERIFY2(!overlayCli.failure, overlayCli.failure ? overlayCli.failure->primary.message.c_str() : "");
    QCOMPARE(overlayCli.exitCode, 0);
    QVERIFY(overlayCli.reads.succeeded > 0);
    QCOMPARE(overlayCli.reads.failed, std::size_t{0});
    QCOMPARE(findFieldValue(findFieldValue, overlayCli.sections, "Overlay options"), std::optional<std::string>{"Not supported"});

    const auto volumeCli = app::executeConsoleCommand(app::parseUwfmgrArguments({"volume", "get-config"}), *rig.system, consoleEnv);
    QVERIFY2(!volumeCli.failure, volumeCli.failure ? volumeCli.failure->primary.message.c_str() : "");
    QCOMPARE(volumeCli.exitCode, 0);
    QVERIFY(volumeCli.reads.succeeded > 0);
    QCOMPARE(volumeCli.reads.failed, std::size_t{0});
    QCOMPARE(findFieldValue(findFieldValue, volumeCli.sections, "Observed count"), std::optional<std::string>{"1"});
    const auto inventoryStatus = findFieldValue(findFieldValue, volumeCli.sections, "Inventory");
    QVERIFY(inventoryStatus && inventoryStatus->find("Partial") != std::string::npos);
    QCOMPARE(findFieldValue(findFieldValue, volumeCli.sections, "Swapfile host"), std::optional<std::string>{"Not supported"});

    // FilterChange disposition lifts ROM restriction on WMI-only, restoring ordinary writes.
    rig.host->romDisposition = core::RomDispositionFlags::FilterChange;
    QVERIFY(rig.system->refreshState().succeeded());
    const auto liftedWrite = rig.system->execute(EditRegistryExclusion{"HKEY_LOCAL_MACHINE\\SOFTWARE\\WmiAfterFilterChange", ExclusionAction::Add});
    QVERIFY2(liftedWrite.succeeded(), liftedWrite.failure ? liftedWrite.failure->message.c_str() : "");
    rig.host->romDisposition = 0;

    QCOMPARE(rig.host->cspSuccessfulReads, std::size_t{0});
    QCOMPARE(rig.host->cspSuccessfulWrites, std::size_t{0});
    QCOMPARE(rig.host->nativeReadCalls, std::size_t{0});
    QVERIFY(rig.host->nativeWrites.empty());
  }

  void cspOnlyEndToEndConfigurationAndMaintenanceWorkflow() {
    // Realistic CSP-only host: WMI absent, CSP available, Native absent.
    ThreeBackendRig rig(WmiMode::Absent, CspMode::Available, NativeMode::Absent);

    // Step 1: Configure while Current UWF is disabled through UwfConfigurationRepository.
    rig.host->current.filterEnabled = false;
    rig.host->next.filterEnabled = false;
    const auto initial = rig.stateSource->readOperation()({});
    QVERIFY(initial.snapshot.uwfAvailable);
    QCOMPARE(initial.snapshot.current.persistDomainSecretKey, std::optional<bool>{true});
    QCOMPARE(initial.snapshot.next.persistDomainSecretKey, std::optional<bool>{});
    QCOMPARE(initial.snapshot.current.persistTSCAL, std::optional<bool>{});
    QVERIFY(initial.overlayPolicy.next.flags.isAvailable());

    const auto configRepo = app::uwfConfigurationRepository(rig.system);
    app::OverlayPolicyDelta policyDelta;
    policyDelta.passthrough = true;
    const auto policyResult = configRepo->applyOverlayPolicy(policyDelta, initial.overlayPolicy);
    QVERIFY2(!policyResult.failed(), "Overlay policy apply should succeed end-to-end with CSP as sole backend");

    app::ConfigurationSettingsPhase settingsPhase;
    settingsPhase.settings.setFilterEnabled = true;
    settingsPhase.settings.setOverlay.maximumSizeMb = 3072;
    settingsPhase.settings.addFileExclusions[kPrimaryVolumeName] = {"\\CspApplied\\Data.bin"};
    settingsPhase.settings.addRegistryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\CspApplied"};
    settingsPhase.settings.setPersistDomainSecretKey = true;
    settingsPhase.settings.setPersistTSCAL = true;
    const auto settingsResult = configRepo->prepareSettings(settingsPhase, initial.snapshot.next.volumes)();
    QVERIFY2(!settingsResult.failed(), "Settings apply should succeed end-to-end with CSP as sole backend");

    const auto swapfile = rig.system->execute(CreateSwapfile{kPrimaryVolumeId});
    QVERIFY2(swapfile.succeeded(), swapfile.failure ? swapfile.failure->message.c_str() : "");
    QCOMPARE(rig.host->next.volumes.at(kPrimaryVolumeId).swapfileSize, std::uint32_t{1});

    const auto refreshed = rig.stateSource->readOperation()({});
    QVERIFY(refreshed.snapshot.uwfAvailable);
    QCOMPARE(refreshed.snapshot.next.filter.enabled, true);
    QCOMPARE(refreshed.snapshot.next.overlay.maximumSizeMb, std::uint32_t{3072});
    QCOMPARE(refreshed.snapshot.current.persistDomainSecretKey, std::optional<bool>{true});
    QCOMPARE(refreshed.snapshot.next.persistDomainSecretKey, std::optional<bool>{});
    QVERIFY(rig.host->next.persistDomainSecretKey);
    QVERIFY(rig.host->next.persistTscal);
    QVERIFY(refreshed.overlayPolicy.next.flags.isAvailable());
    QCOMPARE(refreshed.overlayPolicy.next.flags.valuePtr()->raw, flags::persistent | flags::passthrough);
    const auto& nextCspFiles = refreshed.snapshot.next.fileExclusions.at(kPrimaryVolumeName);
    QVERIFY(std::ranges::find(nextCspFiles, std::string{"\\CspApplied\\Data.bin"}) != nextCspFiles.end());
    QVERIFY(std::ranges::find(refreshed.snapshot.next.registryExclusions, std::string{"HKEY_LOCAL_MACHINE\\SOFTWARE\\CspApplied"}) !=
            refreshed.snapshot.next.registryExclusions.end());

    // Step 2: Simulate reboot into active protected session and verify CSP reads
    // OverlayFlags/OverlayCommit/ResetPersistentState, applies ordinary live edits,
    // and cleanly reports Unsupported for Exec-only operations (CommitFile, GetOverlayFiles).
    rig.host->current = rig.host->next;
    const auto activeState = rig.stateSource->readOperation()({});
    QVERIFY(activeState.snapshot.uwfAvailable);
    QVERIFY(activeState.snapshot.current.filter.enabled);
    QCOMPARE(activeState.snapshot.runtime.fullCommit, std::optional<bool>{false});
    QVERIFY(activeState.overlayPolicy.current.flags.isAvailable());
    QVERIFY(activeState.overlayPolicy.resetPersistentState.isAvailable());

    app::ConfigurationSettingsPhase liveEdit;
    liveEdit.settings.setOverlay.warningThresholdMb = 1280;
    const auto liveResult = configRepo->prepareSettings(liveEdit, activeState.snapshot.next.volumes)();
    QVERIFY2(!liveResult.failed(), "Ordinary live threshold edit should succeed on CSP-only");
    QCOMPARE(rig.host->warningThreshold, std::uint32_t{1280});

    const auto unsupportedCommit = rig.system->execute(CommitFile{kPrimaryVolumeId, "\\Dirty\\Sample.bin"});
    QVERIFY(unsupportedCommit.failure.has_value());
    QCOMPARE(unsupportedCommit.failure->kind, ErrorKind::Unsupported);

    const auto unsupportedFiles = rig.system->execute(GetOverlayFiles{kPrimaryVolumeId});
    QVERIFY(unsupportedFiles.failure.has_value());
    QCOMPARE(unsupportedFiles.failure->kind, ErrorKind::Unsupported);

    // CLI aggregate get-config succeeds on CSP-only (degrading Servicing to "Not supported"),
    // while explicit servicing get-config still reports Unsupported (exit code 50).
    struct CspConsoleEnv final : app::ConsoleEnvironment {
      app::ConsoleVolumeTarget resolveVolume(const std::string&) const override { return {kPrimaryVolumeId, "C:", true}; }
      app::ConsoleFileTarget resolveFile(const std::string& p) const override { return {kPrimaryVolumeId, p}; }
    } consoleEnv;
    const auto fullCli = app::executeConsoleCommand(app::parseUwfmgrArguments({"get-config"}), *rig.system, consoleEnv);
    QVERIFY2(!fullCli.failure, fullCli.failure ? fullCli.failure->primary.message.c_str() : "");
    QCOMPARE(fullCli.exitCode, 0);
    QVERIFY(fullCli.reads.succeeded > 0);
    QCOMPARE(fullCli.reads.failed, std::size_t{0});
    const auto findFieldValue = [](const auto& self, const std::vector<app::ConsoleSection>& sections, const std::string& fieldName) -> std::optional<std::string> {
      for (const auto& section : sections) {
        for (const auto& field : section.fields)
          if (field.name == fieldName && !field.failure) return field.value;
        if (const auto nested = self(self, section.children, fieldName)) return nested;
      }
      return std::nullopt;
    };
    QCOMPARE(findFieldValue(findFieldValue, fullCli.sections, "Servicing"), std::optional<std::string>{"Not supported"});
    const auto servicingCli = app::executeConsoleCommand(app::parseUwfmgrArguments({"servicing", "get-config"}), *rig.system, consoleEnv);
    QVERIFY(servicingCli.failure.has_value());
    QCOMPARE(servicingCli.failure->primary.kind, ErrorKind::Unsupported);
    QCOMPARE(servicingCli.exitCode, 50);

    QVERIFY(rig.host->wmiQueries.empty());
    QVERIFY(rig.host->wmiWrites.empty());
    QVERIFY(rig.host->cspSuccessfulReads > 0);
    QVERIFY(rig.host->cspSuccessfulWrites > 0);
    QCOMPARE(rig.host->nativeReadCalls, std::size_t{0});
    QVERIFY(rig.host->nativeWrites.empty());
  }

  void wmiOmittedProtectedVolumeIsConfirmedInsteadOfSkipped() {
    // End-to-end WMI-only host where a protected data volume (D:) has empty VolumeName
    // in SELECT * FROM UWF_Volume (omitted by enumeration), while exact GUID lookup
    // returns Protected=true. Verify staging NEVER skips D: as AlreadyPersistent, an
    // unregistered volume (E:) IS confirmed absent via GetVolumeProperty, and an omitted
    // protected system volume (C:) is recovered during refresh so registry persistence
    // never falsely reports AlreadyPersistent.
    ThreeBackendRig rig(WmiMode::Available, CspMode::AbsentClass, NativeMode::Absent);
    // Start with only C: in physical mounts so D: is not yet observed physically.
    rig.volumes->volumes.resize(1);
    MatrixVolume secondary;
    secondary.driveLetter = "D:";
    secondary.protectedVolume = true;
    secondary.bindByDriveLetter = false;
    rig.host->current.volumes.emplace(kSecondaryVolumeId, secondary);
    rig.host->next.volumes.emplace(kSecondaryVolumeId, secondary);
    rig.host->wmiEmptyVolumeNameIds.insert(kSecondaryVolumeId);

    const auto state = rig.stateSource->readOperation()({});
    QVERIFY(state.snapshot.uwfAvailable);
    const auto facts = rig.system->stateSnapshot();
    QVERIFY(!facts->current.volumes.complete());
    // Secondary volume was omitted from WMI enumeration and not yet in physical mounts:
    // protection stays unknown (nullopt), NOT falsely marked unprotected (false), until
    // confirmed via exact GetVolume.
    QCOMPARE(volumeProtection(facts->current, kSecondaryVolumeId), std::nullopt);
    QCOMPARE(volumeProtection(facts->current, kGuidOnlyVolumeId), std::nullopt);

    const auto maintenanceRepo = app::uwfMaintenanceRepository(rig.system);
    // Truly absent volume is confirmed via exact GetVolume NotFound -> AlreadyPersistent.
    QCOMPARE(maintenanceRepo->automaticFileCommitDisposition(kGuidOnlyVolumeId), app::AutomaticCommitDisposition::AlreadyPersistent);
    QCOMPARE(maintenanceRepo->fileCommitRequirement(kGuidOnlyVolumeId), app::CommitRequirement::alreadyPersistent());
    QVERIFY(rig.system->stateSnapshot()->current.volumes.absent().contains(kGuidOnlyVolumeId));

    // Staging across 2 protected volumes (C: from GetVolumes + omitted D: lazily confirmed
    // on demand while current.volumes only contains C:) refreshes m_volumes and commits BOTH.
    {
      auto withPhysicalD = rig.system->state();
      withPhysicalD.targets[kSecondaryVolumeId].physicalDriveLetters = std::vector<std::string>{"D:"};
      rig.system->updateState(std::move(withPhysicalD));
      QCOMPARE(volumeProtection(rig.system->stateSnapshot()->current, kSecondaryVolumeId), std::nullopt);
      struct MultiVolumeStagingSource final : app::CommitTraversalSource {
        std::optional<app::CommitNode> inspect(const app::CommitNode& target) const override { return target; }
        QString enumerateChildren(const app::CommitNode&, std::stop_token, const app::CommitNodeVisitor&) const override { return {}; }
        bool exists(const app::CommitNode&) const override { return true; }
        std::string driveLetterForPath(const QString& path) const override { return path.left(2).toStdString(); }
        app::FileCommitTarget resolveFileTarget(const QString& path) const override {
          return {path.startsWith(QStringLiteral("C:"), Qt::CaseInsensitive) ? kPrimaryVolumeId : kSecondaryVolumeId, path.mid(2)};
        }
      };
      rig.host->wmiWrites.clear();
      app::FileStagingCommitter multiCommitter(maintenanceRepo, std::make_shared<MultiVolumeStagingSource>());
      auto multiPlan = multiCommitter.plan(
          {{app::FileStagingKind::File, QStringLiteral("C:\\Staged\\first.bin")}, {app::FileStagingKind::File, QStringLiteral("D:\\Staged\\doc.bin")}});
      QCOMPARE(multiPlan.fileCount(), std::size_t{2});
      auto multiOp = multiCommitter.revalidate(multiPlan);
      while (!multiOp.finished()) static_cast<void>(multiOp.advance());
      QVERIFY2(multiOp.result().succeeded(),
               multiOp.result().failures.isEmpty() ? "" : multiOp.result().failures.front().detail.toUtf8().constData());
      QCOMPARE(multiOp.result().committedFiles, std::size_t{2});
    }

    // Once D: is observed as a physical mount, refreshUwfStateWithPhysicalInventory
    // reconciles it via GetVolume on the very first refresh (preserving DriveLetter="D:")
    // so FileStagingCommitter plans AND commits D:\Staged\doc.bin end-to-end!
    rig.volumes->volumes.push_back(core::VolumeInfo{.driveLetter = "D:",
                                                    .volumeName = kSecondaryVolumeName,
                                                    .fileSystem = "NTFS",
                                                    .label = "Data",
                                                    .totalBytes = 100ULL * 1024 * 1024 * 1024,
                                                    .freeBytes = 80ULL * 1024 * 1024 * 1024,
                                                    .physical = {true, true}});
    const auto withSecondaryState = rig.stateSource->readOperation()({});
    QVERIFY(withSecondaryState.snapshot.uwfAvailable);
    QCOMPARE(volumeProtection(rig.system->stateSnapshot()->current, kSecondaryVolumeId), std::optional{true});
    QCOMPARE(rig.system->stateSnapshot()->current.volumes.find(kSecondaryVolumeId)->driveLetter, std::optional<std::string>{"D:"});
    QCOMPARE(maintenanceRepo->automaticFileCommitDisposition(kSecondaryVolumeId), app::AutomaticCommitDisposition::CheckDurability);
    // Current=Disk proves ROM inactive (exclusions bypass writes).
    QCOMPARE(maintenanceRepo->fileCommitRequirement(kSecondaryVolumeId), app::CommitRequirement::requiresUwfCommit(true));

    struct StagingSource final : app::CommitTraversalSource {
      std::optional<app::CommitNode> inspect(const app::CommitNode& target) const override { return target; }
      QString enumerateChildren(const app::CommitNode&, std::stop_token, const app::CommitNodeVisitor&) const override { return {}; }
      bool exists(const app::CommitNode&) const override { return true; }
      std::string driveLetterForPath(const QString&) const override { return "D:"; }
      app::FileCommitTarget resolveFileTarget(const QString& path) const override { return {kSecondaryVolumeId, path.mid(2)}; }
    };
    rig.host->wmiWrites.clear();
    app::FileStagingCommitter committer(maintenanceRepo, std::make_shared<StagingSource>());
    auto plan = committer.plan({{app::FileStagingKind::File, QStringLiteral("D:\\Staged\\doc.bin")}});
    QCOMPARE(plan.fileCount(), std::size_t{1});
    auto operation = committer.revalidate(plan);
    while (!operation.finished()) static_cast<void>(operation.advance());
    const auto& commitResult = operation.result();
    QVERIFY2(commitResult.succeeded(),
             commitResult.failures.isEmpty() ? "" : commitResult.failures.front().detail.toUtf8().constData());
    QCOMPARE(commitResult.committedFiles, std::size_t{1});
    QCOMPARE(commitResult.skippedEntries, std::size_t{0});
    QCOMPARE(commitResult.skippedFiles, std::size_t{0});
    QVERIFY(std::ranges::any_of(rig.host->wmiWrites, [](const std::string& w) { return w == std::string("vol-current-") + kSecondaryVolumeId + "::CommitFile"; }));

    // CommitRuntime refresh also reconciles the omitted physical volume D: with real DriveLetter="D:".
    Context commitRefreshContext;
    commitRefreshContext.refreshScope = RefreshScope::CommitRuntime;
    QVERIFY(rig.system->refreshState(commitRefreshContext).succeeded());
    QCOMPARE(volumeProtection(rig.system->stateSnapshot()->current, kSecondaryVolumeId), std::optional{true});
    QCOMPARE(rig.system->stateSnapshot()->current.volumes.find(kSecondaryVolumeId)->driveLetter, std::optional<std::string>{"D:"});

    // Omitted protected system volume (C:) is recovered during refresh so
    // registryWriteRequirement() never falsely reports AlreadyPersistent.
    rig.host->wmiEmptyVolumeNameIds.insert(kPrimaryVolumeId);
    QVERIFY(rig.system->refreshState().succeeded());
    QCOMPARE(volumeProtection(rig.system->stateSnapshot()->current, kPrimaryVolumeId), std::optional{true});
    QCOMPARE(maintenanceRepo->registryWriteRequirement(), app::CommitRequirement::requiresUwfCommit(true));
    // Under Current=RAM on WMI-only, exclusions cannot be trusted to bypass writes.
    rig.host->current.overlayType = static_cast<std::uint32_t>(core::OverlayType::RAM);
    QVERIFY(rig.system->refreshState().succeeded());
    QCOMPARE(maintenanceRepo->fileCommitRequirement(kSecondaryVolumeId), app::CommitRequirement::requiresUwfCommit(false));
    QCOMPARE(maintenanceRepo->registryWriteRequirement(), app::CommitRequirement::requiresUwfCommit(false));
  }

  void wmiMissingOrNullDriveLetterBlocksFileDeletionWhileExplicitEmptyAllowsGuidOnly() {
    ThreeBackendRig rig(WmiMode::Available, CspMode::AbsentClass, NativeMode::Absent);
    rig.host->current.filterEnabled = true;
    rig.host->current.volumes.at(kPrimaryVolumeId).protectedVolume = true;
    rig.host->next = rig.host->current;

    // 1. Missing DriveLetter -> unknown (std::nullopt) -> blocks CommitFileDeletion before WMI dispatch.
    rig.host->current.volumes.at(kPrimaryVolumeId).wmiMissingDriveLetter = true;
    rig.host->current.volumes.at(kPrimaryVolumeId).wmiNullDriveLetter = false;
    QVERIFY(rig.system->refreshState().succeeded());
    QCOMPARE(rig.system->stateSnapshot()->current.volumes.find(kPrimaryVolumeId)->driveLetter, std::nullopt);
    rig.host->resetCounters();
    const auto missingResult = rig.system->execute(CommitFileDeletion{kPrimaryVolumeId, "\\Dirty\\gone.bin"});
    QVERIFY(missingResult.failure.has_value());
    QCOMPARE(missingResult.failure->kind, ErrorKind::Unavailable);
    QCOMPARE(missingResult.effect, Effect::None);
    QVERIFY(rig.host->wmiWrites.empty());

    // 2. VT_NULL DriveLetter -> unknown (std::nullopt) -> blocks CommitFileDeletion before WMI dispatch.
    rig.host->current.volumes.at(kPrimaryVolumeId).wmiMissingDriveLetter = false;
    rig.host->current.volumes.at(kPrimaryVolumeId).wmiNullDriveLetter = true;
    QVERIFY(rig.system->refreshState().succeeded());
    QCOMPARE(rig.system->stateSnapshot()->current.volumes.find(kPrimaryVolumeId)->driveLetter, std::nullopt);
    rig.host->resetCounters();
    const auto nullResult = rig.system->execute(CommitFileDeletion{kPrimaryVolumeId, "\\Dirty\\gone.bin"});
    QVERIFY(nullResult.failure.has_value());
    QCOMPARE(nullResult.failure->kind, ErrorKind::Unavailable);
    QCOMPARE(nullResult.effect, Effect::None);
    QVERIFY(rig.host->wmiWrites.empty());

    // 3. Explicit empty DriveLetter ("") -> confirmed GUID-only -> allows CommitFileDeletion dispatch.
    rig.host->current.volumes.at(kPrimaryVolumeId).wmiNullDriveLetter = false;
    rig.host->current.volumes.at(kPrimaryVolumeId).driveLetter.clear();
    QVERIFY(rig.system->refreshState().succeeded());
    QCOMPARE(rig.system->stateSnapshot()->current.volumes.find(kPrimaryVolumeId)->driveLetter, std::optional<std::string>{std::string{}});
    rig.host->resetCounters();
    const auto emptyResult = rig.system->execute(CommitFileDeletion{kPrimaryVolumeId, "\\Dirty\\gone.bin"});
    QVERIFY2(emptyResult.succeeded(), emptyResult.failure ? emptyResult.failure->message.c_str() : "");
    QCOMPARE(emptyResult.effect, Effect::Confirmed);
    QVERIFY(std::ranges::any_of(rig.host->wmiWrites, [](const std::string& w) { return w.find("CommitFileDeletion") != std::string::npos; }));
  }

  void nativeSingleVolumeCliIsolatesUnrelatedBrokenVolume() {
    ThreeBackendRig rig(WmiMode::Absent, CspMode::AbsentClass, NativeMode::Available);
    MatrixVolume brokenSecondary;
    brokenSecondary.driveLetter = "D:";
    brokenSecondary.protectedVolume = true;
    brokenSecondary.nativeMissingProtected = true;
    rig.host->current.volumes.emplace(kSecondaryVolumeId, brokenSecondary);
    rig.host->next.volumes.emplace(kSecondaryVolumeId, brokenSecondary);

    // Full inventory fails on Native because D: is missing its required Protected property.
    const auto allVolumes = rig.router->execute(GetVolumes{Session::Current});
    QVERIFY(allVolumes.failure.has_value());
    QCOMPARE(allVolumes.failure->kind, ErrorKind::NotFound);

    // Targeted CLI reports for C: query GetVolume directly and succeed despite broken D:.
    struct NativeCliEnv final : app::ConsoleEnvironment {
      app::ConsoleVolumeTarget resolveVolume(const std::string&) const override { return {kPrimaryVolumeId, "C:", true}; }
      app::ConsoleFileTarget resolveFile(const std::string& p) const override { return {kPrimaryVolumeId, p}; }
    } cliEnv;
    const auto exclusions = app::executeConsoleCommand(app::parseUwfmgrArguments({"file", "get-exclusions", "C:", "current"}), *rig.system, cliEnv);
    QVERIFY2(!exclusions.failure, exclusions.failure ? exclusions.failure->primary.message.c_str() : "");
    QCOMPARE(exclusions.exitCode, 0);
    QCOMPARE(exclusions.reads.failed, std::size_t{0});

    const auto config = app::executeConsoleCommand(app::parseUwfmgrArguments({"volume", "get-config", "C:"}), *rig.system, cliEnv);
    QVERIFY2(!config.failure, config.failure ? config.failure->primary.message.c_str() : "");
    QCOMPARE(config.exitCode, 0);
    QCOMPARE(config.reads.failed, std::size_t{0});
  }
};

}  // namespace

QTEST_APPLESS_MAIN(BackendAvailabilityMatrixTests)
#include "BackendAvailabilityMatrixTests.moc"
