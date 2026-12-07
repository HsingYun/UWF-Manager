// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QThread>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <utility>

#include "application/diagnostics/contracts/LogSource.h"
#include "application/diagnostics/contracts/SystemInformationSource.h"
#include "application/staging/contracts/FileStagingStore.h"
#include "application/staging/policy/AutomaticCommitPolicy.h"
#include "application/state/contracts/ApplicationState.h"
#include "application/volumes/contracts/VolumeRepository.h"
#include "foundation/paths/DriveLetter.h"
#include "simulation/app/ConfigurationState.h"
#include "simulation/app/EnhancedMode.h"
#include "simulation/app/OverlayPolicy.h"
#include "simulation/uwf/FakeUwfBackend.h"

namespace uwf::preview {
class PreviewVolumeRepository final : public app::VolumeRepository {
 public:
  explicit PreviewVolumeRepository(std::vector<core::VolumeInfo> values) : m_volumes(std::move(values)) {}
  std::vector<core::VolumeInfo> read(std::stop_token) const override { return m_volumes; }
  std::string driveForPath(const std::string& path) const override {
    const auto address = app::paths::splitVolumeFilePath(QString::fromStdString(path));
    if (!address) return {};
    for (const auto& volume : m_volumes)
      if (address->volume == volume.driveLetter || address->volume == compat::normalizeVolumeId(volume.volumeName)) return volume.driveLetter;
    return {};
  }
  std::vector<std::string> mountedLetters(const std::string& id) const override {
    for (const auto& volume : m_volumes)
      if (compat::normalizeVolumeId(volume.volumeName) == compat::normalizeVolumeId(id) && !volume.driveLetter.empty()) return {volume.driveLetter};
    return {};
  }
  std::vector<std::string> mountedPaths(const std::string& id) const override {
    std::vector<std::string> paths;
    for (const auto& letter : mountedLetters(id)) paths.push_back(letter + '\\');
    return paths;
  }
  std::string systemDrive() const override {
    for (const auto& volume : m_volumes)
      if (!volume.driveLetter.empty()) return volume.driveLetter;
    return "C:";
  }

 private:
  std::vector<core::VolumeInfo> m_volumes;
};
// Derive runtime fixture facts from physical inventory, independently of UWF registration.
inline uwf::simulation::FakeUwfBackend::State previewUwfState(const app::ApplicationState& source, const std::string& systemDriveLetter) {
  const auto& snapshot = source.snapshot;
  const auto& policy = source.overlayPolicy;
  const auto systemDrive = drive::normalize(systemDriveLetter);
  const auto systemVolume = std::ranges::find_if(
      source.volumes, [&](const core::VolumeInfo& volume) { return !systemDrive.empty() && drive::normalize(volume.driveLetter) == systemDrive; });
  if (systemVolume == source.volumes.end() || systemVolume->volumeName.empty())
    throw std::invalid_argument("The preview system volume is missing from the physical inventory");
  uwf::simulation::FakeUwfBackend::State state;
  const auto session = [](const core::SessionSnapshot& observed, const app::OverlayPolicySession& options) {
    uwf::simulation::FakeUwfBackend::Configuration target;
    target.filterEnabled = observed.filter.enabled;
    target.overlayType = static_cast<std::uint32_t>(observed.overlay.type);
    target.maximumOverlaySize = observed.overlay.maximumSizeMb;
    target.warningThreshold = observed.overlay.warningThresholdMb;
    target.criticalThreshold = observed.overlay.criticalThresholdMb;
    target.overlayFlags = options.flags.observedValue() ? options.flags.observedValue()->raw : 0;
    target.registryExclusions = observed.registryExclusions;
    target.persistDomainSecretKey = observed.persistDomainSecretKey.value_or(false);
    target.persistTscal = observed.persistTSCAL.value_or(false);
    for (const auto& volume : observed.volumes) {
      const auto id = compat::normalizeVolumeId(volume.volumeName);
      uwf::simulation::FakeUwfBackend::VolumeConfiguration configured{
          .volume = {id, volume.driveLetter, volume.isProtected, volume.binding == core::VolumeBinding::DriveLetter, {}},
          .fileExclusions = {},
          .swapfileSize = 0};
      if (const auto found = observed.fileExclusions.find(volume.volumeName); found != observed.fileExclusions.end()) configured.fileExclusions = found->second;
      target.volumes.emplace(id, std::move(configured));
    }
    return target;
  };
  state.current = session(snapshot.current, policy.current);
  state.next = session(snapshot.next, policy.next);
  state.runtime.host.administrator = snapshot.elevated;
  state.runtime.host.systemVolumeId = compat::normalizeVolumeId(systemVolume->volumeName);
  for (const auto& volume : source.volumes) {
    const auto id = compat::normalizeVolumeId(volume.volumeName);
    state.runtime.host.fileMaintenancePrefixes.emplace(id, volume.driveLetter);
    const auto admission = core::physicalVolumeAdmission(volume.physical);
    if (admission != core::PhysicalVolumeAdmission::Unknown)
      state.runtime.host.physicalVolumes.emplace(id, compat::VolumeAdmission{admission != core::PhysicalVolumeAdmission::NotFixedMedia,
                                                                        admission == core::PhysicalVolumeAdmission::Eligible});
  }
  state.runtime.reset.state = static_cast<std::uint32_t>(policy.resetPersistentState.observedValue().value_or(0));
  state.runtime.diagnostics.usageOverride = compat::OverlayUsage{snapshot.runtime.currentConsumptionMb, snapshot.runtime.availableSpaceMb};
  state.runtime.horm.enabled = snapshot.runtime.hormEnabled.value_or(false);
  state.runtime.horm.romDisposition = snapshot.runtime.romDisposition.value_or(0);
  return state;
}

inline void seedPreviewOverlayFiles(simulation::FakeUwfBackend::State& state, const std::string& systemVolume, bool documentation) {
  const auto document = documentation ? R"(\Users\User\Documents\Reports\monthly-report.docx)" : R"(\Users\User\Documents\工作记录.docx)";
  auto& candidates = state.runtime.diagnostics.candidateReports[systemVolume];
  candidates = {{R"(\ProgramData\MyApp\settings.json)", 2048},
                {R"(\Users\User\AppData\Roaming\Code\User\settings.json)", 4096},
                {document, 285184},
                {R"(\Windows\Temp\session.log)", 16384}};
  for (const auto& candidate : candidates) state.overlay.files[{systemVolume, candidate.path}] = "preview file";
  candidates.push_back({R"(\ProgramData\MyApp\Data:$I30:$INDEX_ALLOCATION)", 0});
  candidates.push_back({R"(\$Mft)", 25165824});
  state.durable.directories.insert({systemVolume, R"(\ProgramData\MyApp\Data)"});
}

class PreviewLogSource final : public app::LogSource {
 public:
  explicit PreviewLogSource(QString scenario) : m_scenario(std::move(scenario)) {}
  std::vector<std::string> recentLines() const override {
    if (m_scenario == QLatin1String("failure")) throw std::runtime_error("读取日志失败：拒绝访问。\n0x80070005 · ERROR_ACCESS_DENIED");
    if (m_scenario == QLatin1String("empty")) return {};
    return {"[14:32:08.214 I main] 应用已启动，系统检查完成。",
            "[14:32:08.236 I wmi] 已连接 UWF 管理命名空间。",
            "[14:32:08.451 I ui] 状态刷新完成：2 个磁盘，UWF 可用。耗时 186 ms。",
            "[14:32:11.293 W staging] 已跳过排除路径：C:\\Users\\User\\Documents\\Cache。该路径中的文件不会提交。",
            "[14:32:12.840 I staging] 扫描完成：58,543 个文件，5 个目录。耗时 1,902 ms。",
            "[14:32:13.017 E registry] 枚举注册表键失败：拒绝访问。\n路径：HKEY_LOCAL_MACHINE\\SECURITY\n错误代码：0x80070005（ERROR_ACCESS_DENIED）",
            "[14:32:13.105 I ui] 已在注册表列表中显示访问异常。",
            "[14:32:17.408 D overlay] 覆盖层状态采样完成：已用 1,024 MB，最大 4,096 MB。",
            "[14:33:01.028 I power] 已读取文件暂存列表：5 项。",
            "[14:33:02.935 I power] 安全重启准备完成：58,543 个待提交文件。",
            "[14:33:06.312 I power] 用户取消安全重启。未执行关机或重启。"};
  }
  void clear() override { m_scenario = QStringLiteral("empty"); }

 private:
  QString m_scenario;
};
// Model a slow staging write while the production executor applies the reviewed plan.
class SlowPreviewStagingStore final : public app::FileStagingStore {
 public:
  explicit SlowPreviewStagingStore(std::shared_ptr<app::FileStagingStore> store, std::stop_token stop = {})
      : m_store(std::move(store)), m_stop(std::move(stop)) {}
  QList<app::FileStagingEntry> load() const override { return m_store->load(); }
  void replace(const QList<app::FileStagingEntry>& entries) override {
    std::mutex mutex;
    std::condition_variable_any wait;
    std::unique_lock lock(mutex);
    wait.wait_for(lock, m_stop, std::chrono::seconds{5}, [] { return false; });
    if (m_stop.stop_requested()) return;
    m_store->replace(entries);
  }

 private:
  std::shared_ptr<app::FileStagingStore> m_store;
  std::stop_token m_stop;
};

inline app::AutomaticCommitSummary previewAutomaticCommitSummary(const QString& scenario) {
  app::AutomaticCommitContext context{uwf::simulation::application::diskPersistentPolicy(), {.hormEnabled = false, .romDisposition = 0, .fullCommit = false}};
  const bool retained = scenario == QLatin1String("skip-retained") || scenario == QLatin1String("mixed-retained") ||
                        scenario == QLatin1String("mixed-reasons") || scenario == QLatin1String("skip-unknown-retained");
  if (!retained) {
    context.overlay.current.overlayType = context.overlay.next.overlayType = app::PolicyObservation<std::int64_t>::available(0);
    context.overlay.current.flags = context.overlay.next.flags = app::PolicyObservation<app::OverlayFlags>::available(app::OverlayFlags{0});
  }
  if (scenario == QLatin1String("skip-horm")) {
    context.runtime.hormEnabled = true;
    context.runtime.romDisposition = 2;
    context.overlay.current.flags = context.overlay.next.flags = app::PolicyObservation<app::OverlayFlags>::available(app::OverlayFlags{4});
  } else if (scenario == QLatin1String("skip-rom")) {
    context.overlay.current.flags = context.overlay.next.flags = app::PolicyObservation<app::OverlayFlags>::available(app::OverlayFlags{4});
  } else if (scenario == QLatin1String("skip-transition")) {
    context.runtime.romDisposition = 3;
    context.overlay.current.flags = context.overlay.next.flags = app::PolicyObservation<app::OverlayFlags>::available(app::OverlayFlags{4});
  } else if (scenario == QLatin1String("skip-fullcommit")) {
    context.runtime.fullCommit = true;
    context.runtime.romDisposition = 4;
    context.overlay.current.flags = context.overlay.next.flags = app::PolicyObservation<app::OverlayFlags>::available(app::OverlayFlags{4});
  }
  app::AutomaticCommitSummary summary;
  summary.include(app::automaticFileCommitDisposition(context, true, true));
  if (scenario == QLatin1String("mixed-retained") || scenario == QLatin1String("mixed-reasons"))
    summary.include(app::automaticFileCommitDisposition(context, true, false));
  if (scenario == QLatin1String("mixed-reasons")) summary.include(app::automaticFileCommitDisposition(context, false, false));
  if (scenario == QLatin1String("mixed-reasons") || scenario == QLatin1String("skip-unknown-retained"))
    summary.include(app::automaticFileCommitDisposition(context, std::nullopt, std::nullopt));
  if (scenario == QLatin1String("skip-already-persistent")) {
    summary = {};
    summary.include(app::automaticFileCommitDisposition(context, false, false));
  }
  return summary;
}
class PreviewSystemInformation final : public app::SystemInformationSource {
 public:
  PreviewSystemInformation() {
    m_version.family = app::WindowsFamily::Windows11;
    m_version.productName = "Windows 11 Enterprise";
    m_hardware.totalMemoryBytes = 64ULL << 30;
    m_hardware.graphicsAdapter.name = "RTX 5090";
  }
  uint32_t totalRamMb() const override { return 65536; }
  QString systemDriveLetter() const override { return QStringLiteral("C:"); }
  const app::WindowsVersionInfo& windowsVersion() const override { return m_version; }
  app::SystemHardwareInfo hardware(std::stop_token = {}) const override { return m_hardware; }
  app::SystemDiagnosticFacts diagnostics() const override {
    app::SystemDiagnosticFacts facts;
    facts.windows = m_version;
    facts.architecture = QStringLiteral("x64");
    return facts;
  }

 private:
  app::WindowsVersionInfo m_version;
  app::SystemHardwareInfo m_hardware;
};
}  // namespace uwf::preview
