// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDir>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHoverEvent>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollBar>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTextEdit>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <QWindow>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <utility>

#include "PreviewFileSystem.h"
#include "PreviewFixtures.h"
#include "PreviewRegistry.h"
#include "PreviewHost.h"
#include "application/commit/CommitWorkflow.h"
#include "application/configuration/commands/UwfmgrCommandCodec.h"
#include "application/enhanced/EnhancedModeManager.h"
#include "application/staging/editing/FileStagingDraft.h"
#include "application/staging/contracts/FileStagingTypes.h"
#include "application/uwf/adapters/UwfMaintenanceRepositoryFactory.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "application/uwf/adapters/UwfApplicationStateSource.h"
#include "composition/desktop/DesktopComposition.h"
#include "presentation/appearance/I18n.h"
#include "presentation/appearance/ThemeManager.h"
#include "presentation/controls/navigation/Disclosure.h"
#include "presentation/controls/tables/PathEntryListView.h"
#include "presentation/design/theme/DesignProperties.h"
#include "presentation/dialogs/Dialogs.h"
#include "presentation/models/ItemRoles.h"
#include "presentation/models/PageProxyModel.h"
#include "presentation/platform/TrayController.h"
#include "presentation/platform/WindowAppearance.h"
#include "presentation/viewmodels/common/ViewModelFactory.h"
#include "presentation/viewmodels/configuration/ImportViewModel.h"
#include "presentation/viewmodels/diagnostics/LogViewModel.h"
#include "presentation/viewmodels/diagnostics/SystemInformationViewModel.h"
#include "presentation/viewmodels/enhanced/EnhancedModeViewModel.h"
#include "presentation/viewmodels/files/FilePickerViewModel.h"
#include "presentation/viewmodels/overlay/OverlayFilesViewModel.h"
#include "presentation/viewmodels/overlay/OverlayViewModel.h"
#include "presentation/viewmodels/registry/RegistryPickerViewModel.h"
#include "presentation/viewmodels/staging/FileStagingResultText.h"
#include "presentation/viewmodels/staging/FileStagingViewModel.h"
#include "presentation/views/commit/CommitInteractionAdapter.h"
#include "presentation/views/commit/CommitReportDialog.h"
#include "presentation/views/configuration/importing/ImportDialog.h"
#include "presentation/views/configuration/overlay/HormUsageDialog.h"
#include "presentation/views/configuration/overlay/OverlayAdvancedDetailsDialog.h"
#include "presentation/views/configuration/overlay/OverlayAdvancedDialog.h"
#include "presentation/views/configuration/overlay/OverlayMaintenanceDialogs.h"
#include "presentation/views/configuration/review/ApplyPlanDialog.h"
#include "application/diagnostics/DiagnosticReportService.h"
#include "presentation/views/diagnostics/LogViewerDialog.h"
#include "presentation/views/diagnostics/SystemInformationDialog.h"
#include "presentation/views/enhanced/EnhancedModeDialog.h"
#include "presentation/views/files/FilePickerDialog.h"
#include "presentation/views/overlay/coordination/OverlayContextMenu.h"
#include "presentation/views/overlay/files/OverlayFilesDialog.h"
#include "presentation/views/power/PowerActionDialog.h"
#include "presentation/views/registry/RegistryPickerDialog.h"
#include "presentation/views/shell/MainWindow.h"
#include "presentation/views/shell/WindowWorkflowFactory.h"
#include "simulation/app/ConfigurationState.h"
#include "simulation/app/EnhancedMode.h"
#include "simulation/app/MemoryFileStagingStore.h"
#include "simulation/app/OverlayPolicy.h"
#include "simulation/app/SimulatedUwf.h"
#include "simulation/uwf/FakeUwfBackend.h"
using namespace uwf;
using namespace uwf::preview;

int main(int argc, char** argv) {
  QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
  QApplication application(argc, argv);
  const auto arguments = application.arguments();
  const auto value = [&](const QString& name, const QString& fallback = QString{}) {
    const auto position = arguments.indexOf(name);
    return position >= 0 && position + 1 < arguments.size() ? arguments[position + 1] : fallback;
  };
  application.setApplicationName("UWF Manager Preview");
  const auto output = value(QStringLiteral("--output"), value(QStringLiteral("--screenshot")));
  const bool interactive =
      arguments.contains(QStringLiteral("--live")) || arguments.contains(QStringLiteral("--smoke-test")) || (output.isEmpty() && host::defaultInteractive());
  if (output.isEmpty() && !interactive) return 2;
  if (!output.isEmpty()) QDir().mkpath(QFileInfo(output).absolutePath());
  const auto page = value(QStringLiteral("--page"), QStringLiteral("main"));
  const auto scenario = value(QStringLiteral("--scenario"), QStringLiteral("normal"));
  const bool applyProgress = page == QLatin1String("review") && scenario.startsWith(QLatin1String("apply-"));
  const bool docs = arguments.contains(QStringLiteral("--docs"));
  const bool visibleCapture = arguments.contains(QStringLiteral("--visible-capture"));
  if (docs && QGuiApplication::platformName() != QLatin1String("windows")) return 6;
  const bool importPage = page == QLatin1String("import");
  const bool mainPage = page == QLatin1String("main") || page == QLatin1String("overview");
  const bool stagingScenario = mainPage && scenario.startsWith(QLatin1String("staging-"));
  QElapsedTimer reviewTimer;
  QJsonObject reviewTimings;
  ui::I18n::instance().setLang(
      ui::I18n::parseLanguageCode(
          value(QStringLiteral("--language"), arguments.contains(QStringLiteral("--english")) ? QStringLiteral("en") : QStringLiteral("zh_CN")))
          .value_or(ui::I18n::Lang::En));
  const auto theme = arguments.contains(QStringLiteral("--dark")) || (interactive && !arguments.contains(QStringLiteral("--light")))
                         ? app::Theme::Dark : app::Theme::Light;
  const auto previewTheme = [theme] { return theme; };
  ui::ThemeManager::instance().applyStartupTheme(std::nullopt, {previewTheme, previewTheme});
  std::unique_ptr<QWidget> documentBackground;
  if (docs) {
    if (auto* screen = application.primaryScreen()) {
      const auto available = screen->availableGeometry();
      documentBackground = std::make_unique<QWidget>(nullptr, Qt::Tool | Qt::FramelessWindowHint);
      documentBackground->setStyleSheet(QStringLiteral("background: white;"));
      documentBackground->setGeometry(available);
      documentBackground->show();
    }
  }
  const auto uwfSystem = std::make_shared<uwf::simulation::FakeUwfBackend>();
  uwfSystem->setTraceEnabled(false);
  auto stagingOwner = std::make_shared<uwf::simulation::application::MemoryFileStagingStore>();
  auto& staging = *stagingOwner;
  app::ApplicationState source;
  auto serviceOwner = std::make_shared<uwf::simulation::application::MemoryEnhancedModeServiceControl>();
  uwf::simulation::application::MemoryEnhancedModeAgent agent;
  source.snapshot = uwf::simulation::application::editableSnapshot();
  source.snapshot.next = source.snapshot.current;
  source.snapshot.current.overlay = {core::OverlayType::RAM, 4096, 3072, 3800};
  source.snapshot.next.overlay = source.snapshot.current.overlay;
  source.snapshot.runtime = {3072, 1024};
  source.snapshot.current.fileExclusions[uwf::simulation::application::fixtureVolumeCName] = {"\\ProgramData\\MyApp\\Logs", "\\Users\\Public\\Documents",
                                                                                              "\\Windows\\Temp", "\\ProgramData\\MyApp\\settings.json"};
  source.snapshot.next.fileExclusions = source.snapshot.current.fileExclusions;
  source.snapshot.current.registryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\MyApp", "HKEY_LOCAL_MACHINE\\SOFTWARE\\HsingYun\\UWF Manager"};
  source.snapshot.next.registryExclusions = source.snapshot.current.registryExclusions;
  source.volumes = {{"C:", uwf::simulation::application::fixtureVolumeCName, "NTFS", "系统", 512ULL << 30, 256ULL << 30, core::VolumeSupport::Supported, {true, true}},
                    {"D:", uwf::simulation::application::fixtureVolumeDName, "NTFS", "数据", 1ULL << 40, 608ULL << 30, core::VolumeSupport::Supported, {true, true}}};
  if (scenario == QLatin1String("unsupported-exfat"))
    source.volumes.push_back({"E:",
                              "Volume{bd2f3e85-b66d-40ed-9c1a-191b4e83f34c}",
                              "exFAT",
                              "Ventoy",
                              476ULL << 30,
                              472ULL << 30,
                              core::VolumeSupport::FileSystemLimited,
                              {true, false}});
  if (docs) {
    source.snapshot.current.fileExclusions[uwf::simulation::application::fixtureVolumeCName] = {"\\ProgramData\\MyApp\\Logs",
                                                                                                "\\ProgramData\\MyApp\\settings.json",
                                                                                                "\\ProgramData\\DeviceAgent\\Logs",
                                                                                                "\\ProgramData\\DeviceAgent\\state.json",
                                                                                                "\\ProgramData\\Kiosk\\Cache",
                                                                                                "\\ProgramData\\Kiosk\\Uploads",
                                                                                                "\\ProgramData\\Microsoft\\Windows\\WER",
                                                                                                "\\ProgramData\\Terminal\\Receipts",
                                                                                                "\\ProgramData\\Terminal\\Reports",
                                                                                                "\\Users\\Public\\Documents",
                                                                                                "\\Users\\Public\\Pictures",
                                                                                                "\\Windows\\Temp"};
    source.snapshot.next.fileExclusions = source.snapshot.current.fileExclusions;
    if (ui::I18n::instance().lang() == ui::I18n::Lang::En) {
      source.volumes[0].label = "System";
      source.volumes[1].label = "Data";
    }
    staging.entries = {{app::FileStagingKind::File, QStringLiteral("C:\\Users\\User\\AppData\\Roaming\\MyApp\\preferences.json")},
                       {app::FileStagingKind::Directory, QStringLiteral("C:\\Projects\\Workspace")},
                       {app::FileStagingKind::Directory, QStringLiteral("C:\\Users\\User\\Documents\\Reports")}};
    serviceOwner->current = uwf::simulation::application::completeEnhancedModeStatus();
    agent.connectOnStart = true;
  }
  if (stagingScenario) {
    staging.entries = {{app::FileStagingKind::File, QStringLiteral("C:\\ProgramData\\DeviceAgent\\state.json")},
                       {app::FileStagingKind::Directory, QStringLiteral("C:\\ProgramData\\DeviceAgent\\Logs")}};
    serviceOwner->current = uwf::simulation::application::completeEnhancedModeStatus();
    agent.connectOnStart = true;
  }
  const auto state = value(QStringLiteral("--state"));
  if (scenario == QLatin1String("hidden-protected")) {
    const auto current = std::string("Volume{aaaaaaaa-1111-2222-3333-444444444444}");
    const auto next = std::string("Volume{bbbbbbbb-1111-2222-3333-444444444444}");
    source.snapshot.current.volumes.push_back({current, {}, true, core::VolumeBinding::VolumeId});
    source.snapshot.next.volumes.push_back({current, {}, false, core::VolumeBinding::VolumeId});
    source.snapshot.next.volumes.push_back({next, {}, true, core::VolumeBinding::VolumeId});
  }
  if (state == QLatin1String("warning")) source.snapshot.runtime = {902, 3194};
  if (state == QStringLiteral("readonly")) source.snapshot.elevated = false;
  if (state == QStringLiteral("unavailable")) {
    source.snapshot.uwfAvailable = false;
    source.snapshot.unavailableReason = "UWF_Overlay.GetOverlayConfig\n0x80041004 · WBEM_E_PROVIDER_FAILURE";
  }
  if (state == QStringLiteral("filter-off")) source.snapshot.current.filter.enabled = source.snapshot.next.filter.enabled = false;
  if (page == QLatin1String("overlay-advanced") || scenario.startsWith(QLatin1String("overlay-"))) {
    source.overlayPolicy = uwf::simulation::application::diskPersistentPolicy();
    source.snapshot.current.overlay.type = source.snapshot.next.overlay.type = core::OverlayType::Disk;
    if (scenario == QLatin1String("readonly")) source.snapshot.elevated = false;
    if (scenario == QLatin1String("dll-failure")) source.overlayPolicy.transportAvailable = false;
    if (scenario == QLatin1String("read-failure")) {
      source.overlayPolicy.current.flags = source.overlayPolicy.next.flags = app::PolicyObservation<app::OverlayFlags>::failed({});
      source.overlayPolicy.resetPersistentState = app::PolicyObservation<std::int64_t>::failed({});
    }
    if (scenario == QLatin1String("unsupported")) source.overlayPolicy.resetPersistentState = app::PolicyObservation<std::int64_t>::unsupported();
    if (scenario == QLatin1String("saved-selector")) source.overlayPolicy.resetPersistentState.setValue(255);
    if (scenario == QLatin1String("reset-pending")) source.overlayPolicy.resetPersistentState.setValue(1);
    if (scenario == QLatin1String("disk-off") || scenario == QLatin1String("ram")) {
      source.snapshot.current.filter.enabled = false;
      source.overlayPolicy.current.filterEnabled.setValue(false);
    }
    if (scenario == QLatin1String("ram") || scenario == QLatin1String("active") || scenario == QLatin1String("rom-active")) {
      source.overlayPolicy.current.overlayType.setValue(0);
      source.overlayPolicy.next.overlayType.setValue(0);
      const app::OverlayFlags flags{scenario == QLatin1String("rom-active") ? (compat::flags::passthrough | compat::flags::readOnlyMedia)
                                                                            : compat::flags::passthrough};
      source.overlayPolicy.current.flags.setValue(flags);
      source.overlayPolicy.next.flags.setValue(flags);
      source.snapshot.current.overlay.type = source.snapshot.next.overlay.type = core::OverlayType::RAM;
    }
  }
  const auto runtimeMode = state.isEmpty() ? scenario : state;
  const bool maintenancePage =
      page == QLatin1String("maintenance") || page == QLatin1String("full-commit") || page == QLatin1String("swap") || page == QLatin1String("horm");
  const bool romMode = runtimeMode.startsWith(QLatin1String("rom-")) || runtimeMode.startsWith(QLatin1String("horm-")) ||
                       page == QLatin1String("full-commit") || page == QLatin1String("horm");
  const bool swapMode = runtimeMode.startsWith(QLatin1String("swap-")) || page == QLatin1String("swap");
  if (romMode || swapMode || maintenancePage) {
    source.overlayPolicy = uwf::simulation::application::diskPersistentPolicy();
    source.snapshot.current.filter.enabled = !swapMode;
    source.snapshot.current.overlay.type = source.snapshot.next.overlay.type = core::OverlayType::RAM;
    source.overlayPolicy.current.filterEnabled.setValue(!swapMode);
    source.overlayPolicy.current.overlayType.setValue(0);
    source.overlayPolicy.next.overlayType.setValue(0);
    source.overlayPolicy.current.flags.setValue(app::OverlayFlags{romMode && runtimeMode != QLatin1String("rom-next") ? compat::flags::readOnlyMedia : 0U});
    source.overlayPolicy.next.flags.setValue(app::OverlayFlags{romMode ? compat::flags::readOnlyMedia : 0U});
    if (runtimeMode.startsWith(QLatin1String("horm-")) || page == QLatin1String("horm")) {
      for (auto& volume : source.snapshot.current.volumes) volume.isProtected = true;
      for (auto& volume : source.snapshot.next.volumes) volume.isProtected = true;
    }
  }
  if (runtimeMode == QLatin1String("horm-filter-off")) {
    source.snapshot.current.filter.enabled = source.snapshot.next.filter.enabled = false;
    source.overlayPolicy.current.filterEnabled.setValue(false);
    source.overlayPolicy.next.filterEnabled.setValue(false);
  }
  if (stagingScenario) {
    const bool alreadyPersistent = scenario == QLatin1String("staging-already-persistent");
    source.overlayPolicy = uwf::simulation::application::diskPersistentPolicy();
    source.snapshot.current.overlay.type = source.snapshot.next.overlay.type = core::OverlayType::Disk;
    source.snapshot.current.filter.enabled = source.snapshot.next.filter.enabled = !alreadyPersistent;
    source.overlayPolicy.current.filterEnabled.setValue(!alreadyPersistent);
    source.overlayPolicy.next.filterEnabled.setValue(!alreadyPersistent);
  }
  auto ports = host::desktopPorts(source.volumes, uwfSystem, page == QLatin1String("picker") ? scenario : QString{});
  const bool aboutPage = page == QLatin1String("about");
  if (aboutPage) {
    const auto target = value(QStringLiteral("--export-path"), QStringLiteral("C:/Program Files/UWF Manager/Service/UWF.ini"));
    ports.applicationDirectory = QFileInfo(target).absolutePath();
    using Outcome = app::TextFileCreationResult::Outcome;
    const auto exists = std::make_shared<std::atomic_bool>(scenario == QLatin1String("about-exists"));
    const auto error = value(QStringLiteral("--export-error"), QStringLiteral("Access denied (0x00000005)."));
    ports.createText = [exists, fail = scenario == QLatin1String("about-failure"), error](const QString&, const QString&) {
      if (fail) return app::TextFileCreationResult{Outcome::Failed, error};
      return app::TextFileCreationResult{exists->exchange(true) ? Outcome::AlreadyExists : Outcome::Created, {}};
    };
  }
  const auto system = ports.systemInformation;
  auto runtimeState = previewUwfState(source, system->systemDriveLetter().toStdString());
  for (const auto& entry : std::as_const(staging.entries)) {
    const auto target = ports.traversal->resolveFileTarget(entry.path);
    const simulation::FakeUwfBackend::FileAddress address{target.volumeId, target.relativePath.toStdString()};
    if (entry.kind == app::FileStagingKind::Directory)
      runtimeState.durable.directories.insert(address);
    else
      runtimeState.durable.files[address] = "staged file";
  }
  const auto systemVolume = compat::normalizeVolumeId(source.volumes.front().volumeName);
  if (page == QLatin1String("overlay") && scenario != QLatin1String("empty")) seedPreviewOverlayFiles(runtimeState, systemVolume, docs);
  if (page == QLatin1String("commit")) {
    for (const auto path : {R"(\Test\one.txt)", R"(\Test\Branch\two.txt)"}) {
      runtimeState.durable.files[{systemVolume, path}] = "original file";
      runtimeState.overlay.files[{systemVolume, path}] = "edited file";
    }
    for (const auto path : {R"(\Test)", R"(\Test\Branch)"}) runtimeState.durable.directories.insert({systemVolume, path});
  }
  runtimeState.runtime.horm.enabled = runtimeMode == QLatin1String("horm-active") || runtimeMode == QLatin1String("horm-disable");
  if (runtimeState.runtime.horm.enabled) runtimeState.runtime.horm.romDisposition = 2;
  if (runtimeMode == QLatin1String("rom-commit-pending")) runtimeState.runtime.horm.romDisposition = 4;
  if (runtimeMode == QLatin1String("horm-no-hiberfile")) runtimeState.runtime.horm.hiberfileExists = false;
  if (runtimeMode == QLatin1String("horm-unprotected"))
    runtimeState.runtime.horm.fixedVolumeSafety = uwf::simulation::FakeUwfBackend::SafetyObservation::Rejected;
  if (runtimeMode == QLatin1String("horm-state-changed")) runtimeState.runtime.horm.romDisposition = 3;
  if (runtimeMode == QLatin1String("swap-selected") || runtimeMode == QLatin1String("swap-pending")) {
    runtimeState.next.overlayType = 1;
    runtimeState.next.volumes.at(compat::normalizeVolumeId(uwf::simulation::application::fixtureVolumeDName)).swapfileSize = 1;
  }
  std::vector<app::OverlayHormBlockedVolume> blockedVolumes;
  if (runtimeMode == QLatin1String("horm-unprotected")) {
    blockedVolumes = {{QStringLiteral("66666666-7777-8888-9999-aaaaaaaaaaaa"), QStringLiteral("D:")},
                      {QStringLiteral("22222222-3333-4444-5555-666666666666"), QStringLiteral("F:")},
                      {QStringLiteral("aaaaaaaa-bbbb-cccc-dddd-111111111111"), {}},
                      {QStringLiteral("bbbbbbbb-cccc-dddd-eeee-222222222222"), {}},
                      {QStringLiteral("cccccccc-dddd-eeee-ffff-333333333333"), {}}};
  }
  const auto seedPreviewSystem = [&](uwf::simulation::FakeUwfBackend::State state) {
    // The boot partition and the HORM fixture's hidden volumes are outside the drive picker.
    state.runtime.host.physicalVolumes.emplace("dddddddd-eeee-ffff-aaaa-444444444444", compat::VolumeAdmission{true, true});
    for (const auto& volume : blockedVolumes) state.runtime.host.physicalVolumes.emplace(volume.volumeId.toStdString(), compat::VolumeAdmission{true, true});
    seedPreviewFiles(state, source.volumes);
    seedPreviewRegistry(state);
    uwfSystem->seed(std::move(state));
  };
  seedPreviewSystem(std::move(runtimeState));
  if (page == QLatin1String("overlay") && scenario == QLatin1String("failure"))
    uwfSystem->setCapability(compat::GetOverlayFiles{systemVolume}, {compat::Support::Unavailable, "Preview overlay diagnostics unavailable"});
  ports.maintenanceObservations.hibernationCapabilities = [uwfSystem, runtimeMode](const std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Preview power-capability observation canceled");
    return app::OverlayHibernationCapabilities{
        runtimeMode != QLatin1String("horm-no-s4"), uwfSystem->snapshot().runtime.horm.hiberfileExists,
        runtimeMode == QLatin1String("horm-reduced-hiberfile") ? app::HibernationFileType::Reduced : app::HibernationFileType::Full};
  };

  ports.maintenanceObservations.hormVolumeProtection = [uwfSystem, blockedVolumes](const std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Preview observation canceled");
    const auto safety = uwfSystem->snapshot().runtime.horm.fixedVolumeSafety;
    if (safety == uwf::simulation::FakeUwfBackend::SafetyObservation::Unknown)
      throw std::runtime_error("The preview runtime volume observation is unavailable");
    const bool protectedVolumes = safety == uwf::simulation::FakeUwfBackend::SafetyObservation::Satisfied;
    return app::OverlayHormVolumeProtection{protectedVolumes, blockedVolumes, {}};
  };
  if (runtimeMode == QLatin1String("rom-state-unknown"))
    uwfSystem->setCapability(compat::GetBoolean{compat::BooleanProperty::OverlayCommit}, {compat::Support::Unavailable, "Fixture read failure"});
  if (runtimeMode == QLatin1String("rom-commit-unavailable"))
    uwfSystem->setCapability(compat::SetBoolean{compat::BooleanProperty::OverlayCommit, true}, {compat::Support::Unsupported, "Fixture unsupported"});
  if (runtimeMode == QLatin1String("horm-unknown") || runtimeMode == QLatin1String("mode-unknown"))
    uwfSystem->setCapability(compat::GetBoolean{compat::BooleanProperty::HormEnabled}, {compat::Support::Unavailable, "Fixture read failure"});
  if (runtimeMode == QLatin1String("horm-unavailable"))
    uwfSystem->setCapability(compat::SetBoolean{compat::BooleanProperty::HormEnabled, true}, {compat::Support::Unsupported, "Fixture unsupported"});
  std::stop_source previewShutdown;
  const auto capability = source.snapshot.uwfAvailable ? app::UwfCapability::Available : app::UwfCapability::Unavailable;
  if (capability == app::UwfCapability::Unavailable)
    uwfSystem->setCapability(compat::GetBoolean{compat::BooleanProperty::FilterEnabled},
                             {compat::Support::Unsupported, source.snapshot.unavailableReason});
  const auto publishedUwf = simulation::makeSimulatedUwf(uwfSystem);
  const auto projectRuntime = [&] {
    source.snapshot.runtime = app::publishedUwfSnapshot(publishedUwf->state(), capability, source.snapshot.elevated,
                                                        {source.snapshot.runtime.currentConsumptionMb, source.snapshot.runtime.availableSpaceMb})
                                  .runtime;
  };
  projectRuntime();
  const auto stateSource = app::uwfApplicationStateSource(publishedUwf, ports.volumes, source.snapshot.elevated);
  auto services = composition::mainWindowServices(
      {.system = publishedUwf,
       .state = stateSource.get(),
       .staging = stagingOwner,
       .ports = ports,
       .enhancedMode = serviceOwner,
       .agentFactory = [&agent]() -> std::shared_ptr<app::EnhancedModeAgentConnection> {
         return std::shared_ptr<app::EnhancedModeAgentConnection>(&agent, [](app::EnhancedModeAgentConnection*) {});
       }});
  const auto factory = services.viewModelFactory;
  std::unique_ptr<presentation::MainWindowViewModel> importWorkspace;
  std::unique_ptr<ui::MainWindow> window;
  const bool power = page == QStringLiteral("shutdown") || page == QStringLiteral("restart");
  const bool standalonePage = maintenancePage || power || page == QLatin1String("horm-usage") || page == QLatin1String("overlay-advanced") ||
                              page == QLatin1String("picker") || page == QLatin1String("enhanced") || page == QLatin1String("registry") ||
                              page == QLatin1String("review") || page == QLatin1String("hub") || page == QLatin1String("system") ||
                              page == QLatin1String("logs") || page == QLatin1String("commit") || page == QLatin1String("dialogs");
  if (importPage) {
    importWorkspace = services.workflows->mainWindow(factory, system->totalRamMb(), system->systemDriveLetter(), nullptr);
  } else if (mainPage || aboutPage || page == QLatin1String("overlay") || !standalonePage) {
    window = std::make_unique<ui::MainWindow>(std::move(services),
        ui::MainWindowStartup{.compatibilityMode = state == QLatin1String("compatibility"),
                              .hubVisible = docs && page == QLatin1String("overview")});
  }
  auto& fileDialogs = *ports.fileDialogs;
  std::shared_ptr<app::EnhancedModeManager> previewEnhanced;
  std::unique_ptr<QMenu> menu;
  std::unique_ptr<QDialog> panel;
  std::shared_ptr<presentation::ApplyPlanViewModel> reviewModel;
  std::unique_ptr<QWidget> component;
  // Destroy preview UI objects and drain background workers before tearing down
  // preview services, ports, and the simulated UWF backend.
  const auto drainWorkers = qScopeGuard([&] {
    previewShutdown.request_stop();
    component.reset();
    menu.reset();
    panel.reset();
    reviewModel.reset();
    previewEnhanced.reset();
    window.reset();
    importWorkspace.reset();
    if (auto* pool = QThreadPool::globalInstance()) {
      pool->clear();
      pool->waitForDone();
    }
  });
  if (maintenancePage) {
    const auto maintenance = factory->overlayMaintenance();
    maintenance->setInteractionContext(source.snapshot.elevated, false);
    maintenance->refresh();
    if (page == QLatin1String("full-commit"))
      panel = std::make_unique<ui::FullCommitDialog>(maintenance);
    else if (page == QLatin1String("swap"))
      panel = std::make_unique<ui::SwapDialog>(maintenance);
    else if (page == QLatin1String("horm"))
      panel = std::make_unique<ui::HormDialog>(maintenance);
    else {
      auto editor = std::make_shared<app::OverlayPolicyEditor>();
      editor->reset(source.overlayPolicy, source.snapshot);
      auto advanced = std::make_shared<presentation::OverlayAdvancedViewModel>(std::move(editor));
      auto dialog = std::make_unique<ui::OverlayAdvancedDialog>(std::move(advanced), maintenance);
      if (auto* tabs = dialog->findChild<QTabWidget*>(QStringLiteral("overlayAdvancedTabs"))) tabs->setCurrentIndex(1);
      panel = std::move(dialog);
    }
  } else if (page == QLatin1String("horm-usage")) {
    panel = std::make_unique<ui::HormUsageDialog>();
  } else if (page == QLatin1String("overlay-advanced")) {
    auto editor = std::make_shared<app::OverlayPolicyEditor>();
    editor->reset(source.overlayPolicy, source.snapshot);
    if (scenario == QLatin1String("conflict-type")) editor->setOverlayChanges({.type = core::OverlayType::RAM});
    if (scenario == QLatin1String("conflict-reset")) {
      editor->importChanges({.persistent = false, .reset = app::PersistentReset::Clear});
    }
    if (scenario == QLatin1String("draft")) {
      editor->importChanges({.passthrough = false});
    }
    auto model = std::make_shared<presentation::OverlayAdvancedViewModel>(std::move(editor));
    const auto detail = value(QStringLiteral("--detail"));
    if (detail.isEmpty()) {
      auto maintenance = factory->overlayMaintenance();
      maintenance->setInteractionContext(source.snapshot.elevated, false);
      maintenance->refresh();
      panel = std::make_unique<ui::OverlayAdvancedDialog>(std::move(model), std::move(maintenance));
    } else {
      using Details = ui::OverlayAdvancedDetailsDialog;
      const auto field = value(QStringLiteral("--field"));
      const auto selected = field == QLatin1String("persistent") ? Details::Field::Persistent
                            : field == QLatin1String("reset")    ? Details::Field::Reset
                            : field == QLatin1String("rom")      ? Details::Field::ReadOnlyMedia
                                                                 : Details::Field::Passthrough;
      const auto purpose = detail == QLatin1String("reason")      ? Details::Purpose::Restriction
                           : detail == QLatin1String("conflicts") ? Details::Purpose::Conflicts
                                                                  : Details::Purpose::Feature;
      panel = std::make_unique<Details>(model, model->beginEdit(), purpose, selected);
    }
  }
  QWidget trayOwner;
  std::unique_ptr<ui::TrayController> trayPreview;
  QMenu* productionTrayMenu = nullptr;
  if (page == QLatin1String("picker")) {
    using Mode = presentation::FilePickerViewModel::Mode;
    const auto mode = scenario == QLatin1String("folder")     ? Mode::Directory
                      : scenario == QLatin1String("mixed")    ? Mode::Mixed
                      : scenario == QLatin1String("save")     ? Mode::SaveFile
                      : scenario == QLatin1String("multiple") ? Mode::OpenFiles
                                                              : Mode::OpenFile;
    auto model = std::make_shared<presentation::FilePickerViewModel>(mode, ports.files);
    const auto scope = value(QStringLiteral("--scope"));
    if (!scope.isEmpty()) model->setAllowedRoots({scope});
    model->setFilters(ui::I18n::tr("Text and scripts (*.txt *.bat *.ps1 *.cmd);;Text files (*.txt);;All files (*)"));
    panel = std::make_unique<ui::FilePickerDialog>(model, scenario == QLatin1String("folder")     ? ui::I18n::tr("Select folder")
                                                          : scenario == QLatin1String("mixed")    ? ui::I18n::tr("Add files or folders")
                                                          : scenario == QLatin1String("save")     ? ui::I18n::tr("Save file")
                                                          : scenario == QLatin1String("multiple") ? ui::I18n::tr("Select files")
                                                                                                  : ui::I18n::tr("Open configuration file"));
    model->start((scope.startsWith(QLatin1String("D:"), Qt::CaseInsensitive) ? QStringLiteral("D:/") : QStringLiteral("C:/Users/User/Documents")) +
                 (mode == Mode::SaveFile ? QStringLiteral("/uwfmgr-commands.txt") : QString{}));
  }
  if (page == QStringLiteral("enhanced")) {
    serviceOwner->current = uwf::simulation::application::completeEnhancedModeStatus();
    if (scenario == QLatin1String("disabled")) serviceOwner->current = {};
    if (scenario == QLatin1String("stopped")) {
      serviceOwner->current.state = app::EnhancedModeState::Stopped;
      serviceOwner->current.service->runtime.running = false;
    }
    if (scenario == QLatin1String("repair")) {
      serviceOwner->current.state = app::EnhancedModeState::RepairRequired;
      serviceOwner->current.service->config.executableMatches = false;
    }
    if (scenario == QLatin1String("error")) serviceOwner->queryFailure = QStringLiteral("Service status: access denied (0x80070005)");
    previewEnhanced = std::make_shared<app::EnhancedModeManager>(serviceOwner, app::uwfMaintenanceRepository(publishedUwf));
    previewEnhanced->setAgentState(app::EnhancedModeAgentState::Connected);
    auto model = factory->enhancedMode(previewEnhanced);
    if (scenario.startsWith(QLatin1String("automatic-"))) {
      const auto kind = scenario.mid(10);
      const auto summary = previewAutomaticCommitSummary(kind == QLatin1String("mixed")           ? QStringLiteral("mixed-retained")
                                                         : kind == QLatin1String("mixed-reasons") ? kind
                                                                                                  : QStringLiteral("skip-") + kind);
      const auto restriction = kind == QLatin1String("horm")                                         ? app::RuntimeWriteRestriction::HormActive
                               : kind == QLatin1String("fullcommit") || kind == QLatin1String("rom") ? app::RuntimeWriteRestriction::ReadOnlyMediaActive
                                                                                                     : app::RuntimeWriteRestriction::None;
      model->setWriteRestriction(restriction);
      model->setAutomaticCommitSummary(summary);
    }
    panel = std::make_unique<ui::EnhancedModeDialog>(std::move(model));
  }
  if (page == QStringLiteral("registry")) {
    auto registry = ports.registry;
    if (scenario == QLatin1String("error")) registry = std::make_shared<PreviewRegistryBrowser>(uwfSystem, true);
    const auto mode = scenario != QLatin1String("value") && scenario != QLatin1String("delete") ? ui::RegistryPickerDialog::Mode::Exclusion
                      : scenario == QLatin1String("delete")                                     ? ui::RegistryPickerDialog::Mode::DeleteValue
                                                                                                : ui::RegistryPickerDialog::Mode::CommitValue;
    auto dialog = std::make_unique<ui::RegistryPickerDialog>(std::make_shared<presentation::RegistryPickerViewModel>(mode, registry),
                                                             mode == ui::RegistryPickerDialog::Mode::Exclusion ? ui::I18n::tr("Add registry exclusion")
                                                             : scenario == QLatin1String("delete") ? ui::I18n::tr("Select registry key or value to delete")
                                                                                                   : ui::I18n::tr("Select registry key or value"));
    dialog->preselectKey(QStringLiteral("HKLM\\SOFTWARE\\MyApp"));
    panel = std::move(dialog);
  }
  if (page == QStringLiteral("review")) {
    const bool hormDisable = scenario == QLatin1String("horm-disable");
    const bool hormEnable = scenario == QLatin1String("horm-enable");
    const bool fullCommit = scenario == QLatin1String("full-commit");
    const bool storageChange = scenario == QLatin1String("storage-change");
    const bool resetClear = scenario == QLatin1String("reset-clear");
    const bool resetPreserve = scenario == QLatin1String("reset-preserve");
    const bool resetReview = resetClear || resetPreserve;
    const bool nativeMaintenance = hormDisable || hormEnable || fullCommit || storageChange;
    if (nativeMaintenance) {
      source.snapshot.current.filter.enabled = source.snapshot.next.filter.enabled = !storageChange;
      source.snapshot.current.overlay.type = source.snapshot.next.overlay.type = core::OverlayType::RAM;
      source.overlayPolicy = uwf::simulation::application::diskPersistentPolicy();
      source.overlayPolicy.current.filterEnabled.setValue(!storageChange);
      source.overlayPolicy.next.filterEnabled.setValue(!storageChange);
      source.overlayPolicy.current.overlayType.setValue(0);
      source.overlayPolicy.next.overlayType.setValue(0);
      source.overlayPolicy.current.flags.setValue(app::OverlayFlags{storageChange ? 0U : compat::flags::readOnlyMedia});
      source.overlayPolicy.next.flags.setValue(app::OverlayFlags{storageChange ? 0U : compat::flags::readOnlyMedia});
      source.snapshot.runtime.hormEnabled = hormDisable;
      source.snapshot.runtime.fullCommit = false;
      source.snapshot.runtime.romDisposition = hormDisable ? 2U : 0U;
      source.snapshot.runtime.currentOverlayFlags = core::ObservedOverlayFlags::observed(storageChange ? 0U : compat::flags::readOnlyMedia);
      source.snapshot.runtime.systemVolumeProtected = true;
    } else {
      source.snapshot.current.filter.enabled = source.snapshot.next.filter.enabled = false;
    }
    if (resetReview) {
      source.snapshot.current.filter.enabled = source.snapshot.next.filter.enabled = true;
      source.snapshot.current.overlay.type = source.snapshot.next.overlay.type = core::OverlayType::Disk;
      source.overlayPolicy = uwf::simulation::application::diskPersistentPolicy();
      source.overlayPolicy.resetPersistentState.setValue(resetClear ? 0 : 1);
      source.snapshot.runtime.hormEnabled = source.snapshot.runtime.fullCommit = false;
      source.snapshot.runtime.romDisposition = 0;
      source.snapshot.runtime.currentOverlayFlags = core::ObservedOverlayFlags::observed(source.overlayPolicy.current.flags.observedValue()->raw);
      source.snapshot.runtime.systemVolumeProtected = true;
    }
    source.snapshot.current.overlay.maximumSizeMb = source.snapshot.next.overlay.maximumSizeMb = 2048;
    source.snapshot.current.overlay.warningThresholdMb = source.snapshot.next.overlay.warningThresholdMb = 1536;
    source.snapshot.current.overlay.criticalThresholdMb = source.snapshot.next.overlay.criticalThresholdMb = 1900;
    core::PendingChanges changes;
    if (!nativeMaintenance && !resetReview && scenario != QLatin1String("empty") && !scenario.startsWith(QLatin1String("staging-")) &&
        !scenario.startsWith(QLatin1String("bulk-"))) {
      changes.setFilterEnabled = true;
      changes.setOverlay.maximumSizeMb = 4096;
      changes.setOverlay.criticalThresholdMb = 3800;
      changes.addFileExclusions["C:"] = {"C:\\ProgramData\\MyApp"};
    }
    std::shared_ptr<app::FileStagingDraft> draft;
    const int reviewEntries = value(QStringLiteral("--review-entries"), QStringLiteral("0")).toInt();
    for (int index = 0; index < reviewEntries; ++index) changes.addFileExclusions["C:"].push_back("C:\\ProgramData\\Preview\\entry-" + std::to_string(index));
    if (scenario.startsWith(QLatin1String("staging-"))) {
      const QList<app::FileStagingEntry> entries{{app::FileStagingKind::File, QStringLiteral("C:\\Users\\User\\Documents\\settings.json")},
                                                 {app::FileStagingKind::Directory, QStringLiteral("D:\\Data\\Project")}};
      source.snapshot.current.registryExclusions = {"HKEY_LOCAL_MACHINE\\SOFTWARE\\MyApp"};
      source.snapshot.next.registryExclusions = source.snapshot.current.registryExclusions;
      if (scenario != QLatin1String("staging-add")) {
        staging.entries = entries;
        source.snapshot.current.registryExclusions.push_back(std::string(app::kFileStagingRegistryRoot));
        source.snapshot.next.registryExclusions = source.snapshot.current.registryExclusions;
      }
      draft = std::make_shared<app::FileStagingDraft>(stagingOwner);
      static_cast<void>(draft->load());
      draft->replace(scenario == QLatin1String("staging-add")       ? entries
                     : scenario == QLatin1String("staging-partial") ? QList<app::FileStagingEntry>{entries.back()}
                                                                    : QList<app::FileStagingEntry>{});
    }
    if (scenario == QLatin1String("apply-long")) {
      draft = std::make_shared<app::FileStagingDraft>(std::make_shared<SlowPreviewStagingStore>(stagingOwner, previewShutdown.get_token()));
      static_cast<void>(draft->load());
      draft->replace({{app::FileStagingKind::File, QStringLiteral("C:\\ProgramData\\DeviceAgent\\state.json")}});
    }
    reviewTimer.start();
    app::ConfigurationChanges all{changes, {}};
    if (resetReview) all.overlayPolicy.reset = resetClear ? app::PersistentReset::Clear : app::PersistentReset::Preserve;
    if (nativeMaintenance) {
      if (hormDisable || hormEnable) all.maintenance.hormEnabled = hormEnable;
      if (fullCommit) all.maintenance.fullCommit = true;
      if (storageChange) all.maintenance.storageVolume = QString::fromLatin1(uwf::simulation::application::fixtureVolumeDName);
    }
    if (scenario.startsWith(QLatin1String("bulk-"))) {
      all.maintenance.allVolumesProtected = scenario == QLatin1String("bulk-protect");
      source.snapshot.next.volumes.push_back({"Volume{aaaaaaaa-bbbb-cccc-dddd-111111111111}", {}, true, core::VolumeBinding::VolumeId});
    }
    if (scenario.startsWith(QLatin1String("overlay-"))) {
      all.overlayPolicy.passthrough = false;
      if (scenario == QLatin1String("overlay-clear")) all.overlayPolicy.reset = app::PersistentReset::Clear;
      if (scenario == QLatin1String("overlay-cancel")) {
        source.overlayPolicy.resetPersistentState.setValue(1);
        all.overlayPolicy.reset = app::PersistentReset::Preserve;
      }
    }
    seedPreviewSystem(previewUwfState(source, system->systemDriveLetter().toStdString()));
    (void)publishedUwf->refreshState();
    projectRuntime();
    if (scenario == QLatin1String("apply-failure"))
      uwfSystem->inject({.request = compat::SetNumber{compat::NumberProperty::MaximumOverlaySize, 4096}, .operation = {}, .message = "Preview provider failure"});
    std::optional<app::OverlayMaintenanceSnapshot> maintenanceFacts;
    if (!all.maintenance.empty()) {
      const auto maintenance = factory->overlayMaintenance();
      QEventLoop observation;
      QObject::connect(maintenance.get(), &presentation::OverlayMaintenanceViewModel::refreshFinished, &observation, &QEventLoop::quit);
      maintenance->refresh();
      if (maintenance->busy()) observation.exec();
      if (maintenance->hasSnapshot()) maintenanceFacts = maintenance->snapshot();
    }
    auto plan = app::reviewApplicationConfiguration(
        {.changes = std::move(all),
         .snapshot = source.snapshot,
         .policy = source.overlayPolicy,
         .staging = draft ? std::optional{draft->reviewSnapshot()} : std::nullopt,
         .maintenanceSnapshot = std::move(maintenanceFacts)});
    auto model = factory->applyPlan(std::move(plan), std::move(draft));
    reviewTimings.insert(QStringLiteral("modelMs"), static_cast<double>(reviewTimer.nsecsElapsed()) / 1000000.0);
    reviewTimer.restart();
    reviewModel = model;
    panel = std::make_unique<ui::ApplyPlanDialog>(std::move(model), fileDialogs);
    reviewTimings.insert(QStringLiteral("constructMs"), static_cast<double>(reviewTimer.nsecsElapsed()) / 1000000.0);
  }
  if (page == QStringLiteral("hub")) {
    const int percent = scenario == QLatin1String("critical") ? 94 : scenario == QLatin1String("warning") ? 78 : 25;
    const auto used = static_cast<uint32_t>(4096 * percent / 100);
    const app::OverlayUsageEnabled usage({4096U - used, used}, {core::OverlayType::RAM, 4096, 3072, 3800});
    component = host::overlayComponent(value(QStringLiteral("--component")), usage, ports.taskbarHubSupported);
    if (scenario != QLatin1String("floating") && scenario != QLatin1String("taskbar")) {
      trayPreview = std::make_unique<ui::TrayController>(&trayOwner);
      trayPreview->applyUsageState(usage);
      trayPreview->setHubState(true, true);
      trayPreview->setOperationAvailability(true, true);
      productionTrayMenu = trayOwner.findChild<ui::OverlayContextMenu*>();
    }
    if (!component && !productionTrayMenu) {
      auto context = std::make_unique<ui::OverlayContextMenu>();
      context->setOperationAvailability(true, true);
      context->setRestorePositionAvailable(scenario == QLatin1String("floating"));
      context->setHubState(true, true);
      menu = std::move(context);
    }
  }
  if (importPage) {
    QEventLoop initialRead;
    QObject::connect(importWorkspace.get(), &presentation::MainWindowViewModel::stateCommitted, &initialRead, &QEventLoop::quit);
    QObject::connect(importWorkspace.get(), &presentation::MainWindowViewModel::refreshFailed, &initialRead, &QEventLoop::quit);
    importWorkspace->refresh();
    if (importWorkspace->refreshing()) initialRead.exec();
    const auto model = importWorkspace->importModel();
    if (!model) {
      qWarning("The current preview state does not allow configuration imports.");
      return 4;
    }
    QString initialText;
    if (scenario == QLatin1String("report")) {
      initialText = QStringLiteral("uwfmgr filter disable\nuwfmgr volume protect D:\nuwfmgr filter disable\n"
                                   "uwfmgr overlay get-consumption\nuwfmgr overlay set-size bad");
    } else if (scenario == QLatin1String("multiline")) {
      QStringList lines;
      for (int line = 1; line <= 24; ++line) lines.append(line % 4 == 0 ? QString{} : QStringLiteral("line %1  ·  中文输入与 English 123").arg(line));
      initialText = lines.join(u'\n');
    } else if (scenario != QLatin1String("empty")) {
      initialText = QStringLiteral("uwfmgr filter enable\nuwfmgr overlay set-type RAM\nuwfmgr overlay set-size 4096\nuwfmgr volume protect C:\n"
                                   "uwfmgr file add-exclusion \"C:\\ProgramData\\MyApp\"\nuwfmgr registry add-exclusion HKLM\\SOFTWARE\\MyApp");
    }
    auto dialog = std::make_unique<ui::ImportDialog>(model, fileDialogs);
    if (!initialText.isEmpty())
      if (auto* editor = dialog->findChild<QTextEdit*>(QStringLiteral("importTextEdit"))) editor->setPlainText(initialText);
    QObject::connect(dialog.get(), &QDialog::accepted, importWorkspace.get(), [owner = importWorkspace.get(), importer = dialog.get()] {
      if (importer->reviewRequested()) owner->requestReview();
    });
    QObject::connect(importWorkspace.get(), &presentation::MainWindowViewModel::reviewPrepared, dialog.get(),
                     [&](std::shared_ptr<presentation::ApplyPlanViewModel> plan) {
                       ui::ApplyPlanDialog review(std::move(plan), fileDialogs);
                       QObject::connect(&review, &ui::ApplyPlanDialog::safeRestartRequested, importWorkspace.get(), &presentation::MainWindowViewModel::safeRestart);
                       QObject::connect(&review, &ui::ApplyPlanDialog::directRestartRequested, importWorkspace.get(), &presentation::MainWindowViewModel::directRestart);
                       review.exec();
                     });
    QObject::connect(importWorkspace.get(), &presentation::MainWindowViewModel::reviewFailed, dialog.get(),
                     [owner = dialog.get()](const QString& reason) { ui::dialogs::warning(owner, ui::I18n::tr("Review and apply"), reason); });
    panel = std::move(dialog);
    if (scenario == QLatin1String("report")) {
      if (model->preparing())
        QObject::connect(
            model.get(), &presentation::ImportViewModel::availabilityChanged, model.get(), [model, initialText] { model->importText(initialText); },
            Qt::SingleShotConnection);
      else
        model->importText(initialText);
    }
  }
  const auto diagnosticDocument = [&] {
    auto enhancedStatus = uwf::simulation::application::completeEnhancedModeStatus();
    enhancedStatus.agentState = app::EnhancedModeAgentState::Connected;
    auto context = app::DiagnosticReportService::capture({.capability = capability, .snapshot = &source.snapshot, .enhancedMode = &enhancedStatus});
    if (context.uwf.snapshot) context.uwf.snapshot->protectedVolumes = {QStringLiteral("C: · NTFS")};
    auto report = app::DiagnosticReportService(*system).collect(context);
    if (scenario == QLatin1String("failure")) report.system.windowsError = QStringLiteral("Partial inventory failure");
    return presentation::DiagnosticReportViewModel(report, scenario == QLatin1String("failure") ? 0 : system->totalRamMb());
  };
  if (page == QStringLiteral("system")) panel = std::make_unique<ui::SystemInformationDialog>(diagnosticDocument());
  if (page == QStringLiteral("logs"))
    panel = std::make_unique<ui::LogViewerDialog>(std::make_shared<presentation::LogViewModel>(std::make_shared<PreviewLogSource>(scenario)));
  if (page == QStringLiteral("overlay")) {
    window->startInTray();
    panel = window->createOverlayFilesDialog(source.volumes.front());
  }
  QWidget* root = component            ? component.get()
                  : productionTrayMenu ? productionTrayMenu
                  : menu               ? static_cast<QWidget*>(menu.get())
                  : panel              ? static_cast<QWidget*>(panel.get())
                                       : window.get();
  if (root && arguments.contains(QStringLiteral("--solid"))) ui::setSystemBackdropForceSolid(root, true);
  const bool aboutFeedback = aboutPage && (scenario == QLatin1String("about-save") || scenario == QLatin1String("about-exists") ||
                                                                scenario == QLatin1String("about-failure"));
  const bool blocking = aboutPage || power || page == QStringLiteral("commit") || page == QStringLiteral("dialogs");
  reviewTimer.start();
  if (!blocking && root) root->show();
  if (!output.isEmpty() && !reviewTimings.isEmpty()) {
    reviewTimings.insert(QStringLiteral("showMs"), static_cast<double>(reviewTimer.nsecsElapsed()) / 1000000.0);
    QTimer::singleShot(0, &application, [&] {
      reviewTimings.insert(QStringLiteral("firstEventLoopMs"), static_cast<double>(reviewTimer.nsecsElapsed()) / 1000000.0);
      QFile timings(output + QStringLiteral(".timings.json"));
      if (timings.open(QIODevice::WriteOnly)) timings.write(QJsonDocument(reviewTimings).toJson());
    });
  }
  const auto size = value(QStringLiteral("--size"), QStringLiteral("1200x798")).split(u'x');
  if (root && mainPage && size.size() == 2) root->resize(size[0].toInt(), size[1].toInt());
  if (root && panel && arguments.contains(QStringLiteral("--size")) && size.size() == 2) root->resize(size[0].toInt(), size[1].toInt());
  const auto tab = value(QStringLiteral("--tab"));
  const auto selectBusinessTab = [&] {
    if (!root || !mainPage || tab.isEmpty()) return;
    for (auto groups = root->findChildren<QTabWidget*>(QStringLiteral("innerTabs")); auto* tabs : std::as_const(groups))
      if (tabs->isVisibleTo(root)) tabs->setCurrentIndex(tab == QStringLiteral("registry") ? 1 : tab == QStringLiteral("staging") ? 2 : 0);
  };
  selectBusinessTab();
  const auto stagingTabEvidence = [&] {
    QJsonObject evidence;
    if (!root) return evidence;
    for (auto groups = root->findChildren<QTabWidget*>(QStringLiteral("innerTabs")); auto* tabs : std::as_const(groups)) {
      if (!tabs->isVisibleTo(root) || tabs->count() < 3) continue;
      evidence.insert(QStringLiteral("tooltip"), tabs->tabToolTip(2));
      evidence.insert(QStringLiteral("indicator"), ui::tabDecoration(tabs->tabBar(), 2).indicatorIcon);
      evidence.insert(QStringLiteral("currentIndex"), tabs->currentIndex());
      break;
    }
    return evidence;
  };
  QJsonObject stagingRecoveryEvidence;
  if (stagingScenario && scenario == QLatin1String("staging-restored"))
    QTimer::singleShot(250, &application, [&] {
      selectBusinessTab();
      stagingRecoveryEvidence.insert(QStringLiteral("before"), stagingTabEvidence());
      auto restored = uwfSystem->snapshot();
      restored.current.overlayFlags = restored.next.overlayFlags = 0;
      restored.current.overlayType = restored.next.overlayType = 0;
      seedPreviewSystem(std::move(restored));
      window->refresh();
      stagingRecoveryEvidence.insert(QStringLiteral("refreshRequested"), true);
    });
  bool captureComplete = false;
  int captureResult = interactive ? 0 : 1;
  if (aboutPage)
    QTimer::singleShot(0, window.get(), [&] {
      window->showAbout();
      application.exit(captureResult);
    });
  if (!aboutPage && !power && blocking)
    QTimer::singleShot(0, &application, [&] {
      if (page == QLatin1String("dialogs")) {
        if (scenario == QLatin1String("confirm"))
          ui::dialogs::confirm(nullptr, ui::I18n::tr("Discard pending changes?"),
                               ui::I18n::tr("There are pending changes that have not been applied. Continue and discard them?"));
        else
          ui::dialogs::warning(nullptr, ui::I18n::tr("The operation could not be completed"), ui::I18n::tr("Access denied. Check permissions and try again."));
      } else if (scenario == QLatin1String("confirm") || scenario == QLatin1String("delete")) {
        app::CommitWorkflow workflow(app::uwfMaintenanceRepository(publishedUwf), ui::commitInteraction(nullptr, ports.writeText, ports.fileDialogs), ports.traversal);
        const auto rootPath = QStringLiteral("C:\\Test");
        if (scenario == QLatin1String("delete"))
          workflow.commitFileDeletionPath(rootPath);
        else
          workflow.commitFilePath(rootPath);
      } else {
        QList<presentation::CommitReportRow> rows{{presentation::CommitRowStatus::Succeeded, QStringLiteral("C:\\ProgramData\\MyApp\\settings.json"),
                                                   QStringLiteral("—"), ui::I18n::tr("Committed to disk"), true, false, QStringLiteral("settings.json")},
                                                  {presentation::CommitRowStatus::Failed, QStringLiteral("C:\\ProgramData\\MyApp\\Data\\cache.db"),
                                                   QStringLiteral("0x80070005"), ui::I18n::tr("Access denied"), true, true, QStringLiteral("cache.db")}};
        if (scenario == QLatin1String("details")) {
          rows = {{presentation::CommitRowStatus::Failed,
                   QStringLiteral("C:\\Users\\User\\Documents\\项目资料\\年度归档\\设备配置与运行记录\\"
                                  "需要在重启前保存的现场诊断数据与说明\\设备配置备份与现场工作记录.json"),
                   QStringLiteral("0x80070020"),
                   QStringLiteral("文件被其他进程占用，无法提交到磁盘。\n请关闭正在编辑此文件的程序后重试。\n"
                                  "失败详情保留完整路径与错误原因，可选择文本或复制当前记录。"),
                   true, true, QStringLiteral("设备配置备份与现场工作记录.json")}};
          for (int index = 1; index < 12; ++index)
            rows.append({presentation::CommitRowStatus::Succeeded,
                         QStringLiteral("C:\\ProgramData\\MyApp\\Data\\配置记录-%1.json").arg(index, 3, 10, QChar('0')), QStringLiteral("—"),
                         ui::I18n::tr("Committed to disk"), true, false, QStringLiteral("配置记录-%1.json").arg(index, 3, 10, QChar('0'))});
        }
        ui::showCommitReport(
            nullptr, rows, app::CommitOperation::Persist,
            {scenario == QLatin1String("canceled") ? presentation::CommitCompletion::Cause::Canceled : presentation::CommitCompletion::Cause::Finished,
             scenario == QLatin1String("canceled") ? 3 : 0});
      }
      application.exit(captureResult);
    });
  if (power)
    QTimer::singleShot(0, &application, [&] {
      const auto action = page == QStringLiteral("shutdown") ? app::PowerAction::Shutdown : app::PowerAction::Restart;
      app::PowerActionDialogRequest request(action);
      if (scenario.startsWith(QLatin1String("skip-")) || scenario == QLatin1String("mixed-retained")) {
        const auto summary = previewAutomaticCommitSummary(scenario);
        request.pollStagingPreparation = [summary]() -> std::optional<app::PowerStagingPreparation> {
          if (!summary.commitRequired()) return app::PowerStagingNotRequired{summary};
          return app::PowerStagingCommit{24,
                                         [summary] {
                                           app::PowerStagingProgress progress;
                                           progress.processedFiles = progress.totalFiles = 24;
                                           progress.automaticCommit = summary;
                                           return progress;
                                         },
                                         summary};
        };
      } else if (scenario.startsWith(QLatin1String("failure"))) {
        const int failureCount = scenario == QLatin1String("failure100") ? 100 : scenario == QLatin1String("failure8") ? 8 : 2;
        app::FileStagingCommitResult result;
        result.discoveredFiles = static_cast<std::size_t>(failureCount);
        result.failures = {
            {QStringLiteral("C:\\ProgramData\\MyApp\\cache.db"), app::FileStagingCommitFailureKind::ProviderFailure, QStringLiteral("拒绝访问 · 0x80070005")},
            {QStringLiteral("C:\\Users\\User\\Documents\\工作记录.docx"), app::FileStagingCommitFailureKind::ProviderFailure,
             QStringLiteral("文件被占用 · 0x80070020")}};
        for (int index = 2; index < failureCount; ++index) {
          const auto number = QStringLiteral("%1").arg(index + 1, 3, 10, QChar('0'));
          const auto path = index == 2 ? QStringLiteral(
                                             "C:\\Users\\User\\Documents\\项目资料\\年度归档\\设备配置与运行记录\\"
                                             "需要在重启前保存的现场诊断数据与说明\\配置备份-%1.json")
                                             .arg(number)
                                       : QStringLiteral("C:\\ProgramData\\MyApp\\Data\\配置记录-%1.json").arg(number);
          result.failures.append({path, app::FileStagingCommitFailureKind::ProviderFailure,
                                  index % 2 == 0 ? QStringLiteral("拒绝访问 · 0x80070005") : QStringLiteral("文件被占用 · 0x80070020")});
        }
        request.pollStagingPreparation = [result = std::move(result)]() -> std::optional<app::PowerStagingPreparation> {
          return app::PowerStagingFailure{presentation::renderFileStagingResult(result), result};
        };
      } else if (scenario == QLatin1String("infrastructure-failure")) {
        request.pollStagingPreparation = []() -> std::optional<app::PowerStagingPreparation> {
          return app::PowerStagingFailure{
              QStringLiteral("无法读取文件暂存列表。\n原始错误：拒绝访问 · 0x80070005\nRegistry staging store could not be opened.")};
        };
      } else if (scenario != QStringLiteral("empty"))
        request.pollStagingPreparation = [scenario, interactive, &captureComplete]() -> std::optional<app::PowerStagingPreparation> {
          if (scenario == QStringLiteral("preparing")) return std::nullopt;
          return app::PowerStagingCommit{58543, [interactive, &captureComplete] {
                                           return app::PowerStagingProgress{
                                               (interactive || captureComplete) ? app::PowerStagingState::Completed : app::PowerStagingState::InProgress,
                                               17000,
                                               58543,
                                               QStringLiteral("C:\\Users\\User\\AppData\\Roaming\\Code\\User\\settings.json"),
                                               {}};
                                         }};
        };
      QTimer driver;
      driver.setInterval(20);
      if (!interactive && scenario == QStringLiteral("staging")) {
        QObject::connect(&driver, &QTimer::timeout, &application, [&] {
          auto* modal = QApplication::activeModalWidget();
          auto* button = modal
                             ? modal->findChild<QPushButton*>(action == app::PowerAction::Shutdown ? QStringLiteral("dangerBtn") : QStringLiteral("restartBtn"))
                             : nullptr;
          if (button && button->isEnabled()) {
            driver.stop();
            button->click();
          }
        });
        driver.start();
      }
      ui::runPowerActionDialog(nullptr, std::move(request));
      application.exit(captureResult);
    });
  const auto writeBytes = [](const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
  };
  const auto collectWidgetMetrics = [](QWidget* scopeRoot) {
    QJsonArray widgets;
    for (auto children = scopeRoot->findChildren<QWidget*>(); const auto* widget : std::as_const(children)) {
      if (!widget->isVisibleTo(scopeRoot)) continue;
      const auto position = widget->mapTo(scopeRoot, QPoint());
      QJsonObject record{{"class", QString::fromLatin1(widget->metaObject()->className())},
                         {"name", widget->objectName()},
                         {"enabled", widget->isEnabled()},
                         {"x", position.x()},
                         {"y", position.y()},
                         {"w", widget->width()},
                         {"h", widget->height()},
                         {"minimumW", widget->minimumSizeHint().width()},
                         {"minimumH", widget->minimumSizeHint().height()},
                         {"hintH", widget->sizeHint().height()},
                         {"hasHfw", widget->hasHeightForWidth()},
                         {"hfw", widget->heightForWidth(widget->width())},
                         {"fontSize", widget->font().pixelSize()},
                         {"font", widget->font().family()}};
      if (const auto* layout = widget->layout()) {
        record["layoutHasHfw"] = layout->hasHeightForWidth();
        record["layoutHfw"] = layout->heightForWidth(widget->contentsRect().width());
        record["layoutMinimumHfw"] = layout->minimumHeightForWidth(widget->contentsRect().width());
        record["layoutTotalHfw"] = layout->totalHeightForWidth(widget->width());
      }
      if (const auto* label = qobject_cast<const QLabel*>(widget)) record["text"] = label->text();
      if (const auto* editor = qobject_cast<const QTextEdit*>(widget)) record["text"] = editor->toPlainText();
      if (const auto* plainEditor = qobject_cast<const QPlainTextEdit*>(widget)) record["text"] = plainEditor->toPlainText();
      if (const auto* button = qobject_cast<const QAbstractButton*>(widget)) record["checked"] = button->isChecked();
      if (const auto* tabs = qobject_cast<const QTabWidget*>(widget)) {
        record["currentIndex"] = tabs->currentIndex();
        QJsonArray tabFacts;
        for (int index = 0; index < tabs->count(); ++index)
          tabFacts.append(QJsonObject{{"text", tabs->tabText(index)},
                                      {"tooltip", tabs->tabToolTip(index)},
                                      {"indicator", ui::tabDecoration(tabs->tabBar(), index).indicatorIcon}});
        record["tabs"] = tabFacts;
      }
      if (const auto* view = qobject_cast<const QAbstractItemView*>(widget); view && view->model()) {
        QJsonArray rows;
        for (int row = 0; row < std::min(50, view->model()->rowCount()); ++row) {
          const auto index = view->model()->index(row, 0);
          rows.append(QJsonObject{{"text", index.data(Qt::DisplayRole).toString()},
                                  {"status", index.data(presentation::StatusTextRole).toString()},
                                  {"tooltip", index.data(Qt::ToolTipRole).toString()}});
        }
        record["rows"] = rows;
      }
      if (const auto* scroll = qobject_cast<const QScrollBar*>(widget)) record["range"] = scroll->maximum() - scroll->minimum();
      widgets.append(record);
    }
    return widgets;
  };
  // Prepare the same page and control state before either mode enters its event loop.
  if (!interactive) {
    if (auto* screen = application.primaryScreen()) QCursor::setPos(screen->availableGeometry().topLeft());
  }
  QPointer<QWidget> target;
  const auto control = value(QStringLiteral("--control"));
  const auto controlState = value(QStringLiteral("--control-state"), QStringLiteral("rest"));
  QTimer captureTimer;
  const auto finishPreview = [&](const int code, QWidget* const activeRoot = nullptr) {
    captureTimer.stop();
    captureResult = code;
    if (blocking) {
      if (auto* dialog = qobject_cast<QDialog*>(activeRoot ? activeRoot : QApplication::activeModalWidget())) dialog->reject();
    }
    application.exit(code);
  };
  if (applyProgress)
    QTimer::singleShot(100, &application, [&] {
      auto* apply = panel ? panel->findChild<QPushButton*>(QStringLiteral("primaryBtn")) : nullptr;
      if (!apply || !apply->isEnabled()) {
        finishPreview(9);
        return;
      }
      apply->click();
      auto* confirmation = panel->findChild<QDialog*>(QStringLiteral("applyExecutionConfirmation"));
      if (!confirmation) {
        finishPreview(9);
        return;
      }
      confirmation->accept();
    });
  const bool waitForLoad =
      power ? scenario != QStringLiteral("preparing")
            : (page == QStringLiteral("logs") || page == QStringLiteral("overlay") || page == QLatin1String("picker")) && scenario != QStringLiteral("loading");
  const int captureDelay = value(QStringLiteral("--capture-delay"), scenario == QLatin1String("staging-restored") ? QStringLiteral("1100")
                                                                    : waitForLoad                                 ? QStringLiteral("1300")
                                                                                                                  : QStringLiteral("200"))
                               .toInt();
  QTimer::singleShot(captureDelay, &application, [&, root]() mutable {
    if (blocking || applyProgress) root = QApplication::activeModalWidget();
    if (!root && applyProgress) root = panel.get();
    if (!root) return;
    if (arguments.contains(QStringLiteral("--protect-all-draft"))) {
      if (auto* protect = root->findChild<QPushButton*>(QStringLiteral("hormProtectAll")); protect && protect->isEnabled()) protect->click();
    }
    if (mainPage && arguments.contains(QStringLiteral("--volume-index")))
      if (auto* volumes = root->findChild<QTabWidget*>(QStringLiteral("mainTabs"))) volumes->setCurrentIndex(value(QStringLiteral("--volume-index")).toInt());
    if (mainPage && scenario == QLatin1String("tab-hover-leave")) {
      if (auto* volumes = root->findChild<QTabWidget*>(QStringLiteral("mainTabs")); volumes && volumes->count() > 1) {
        auto* bar = volumes->tabBar();
        const auto position = bar->tabRect(1).center();
        volumes->setCurrentIndex(1);
        const auto global = bar->mapToGlobal(position);
        QCursor::setPos(global);
        QEnterEvent enter(position, bar->mapTo(bar->window(), position), global);
        QApplication::sendEvent(bar, &enter);
        QHoverEvent hovered(QEvent::HoverMove, position, global, {}, Qt::NoModifier);
        QApplication::sendEvent(bar, &hovered);
        QTimer::singleShot(60, bar, [bar, volumes] {
          volumes->setCurrentIndex(0);
          QCursor::setPos(bar->mapToGlobal(QPoint(-20, -20)));
          QEvent leave(QEvent::Leave);
          QApplication::sendEvent(bar, &leave);
          QHoverEvent left(QEvent::HoverLeave, QPointF(-1, -1), QCursor::pos(), {}, Qt::NoModifier);
          QApplication::sendEvent(bar, &left);
        });
      }
    }
    if (page == QLatin1String("review") && arguments.contains(QStringLiteral("--command-preview")))
      if (auto* tabs = root->findChild<QTabWidget*>(QStringLiteral("reviewTabs"))) tabs->setCurrentIndex(1);
    if ((!mainPage || docs) && arguments.contains(QStringLiteral("--size")) && size.size() == 2) root->resize(size[0].toInt(), size[1].toInt());
    if (docs) {
      if (auto* screen = root->screen() ? root->screen() : application.primaryScreen()) {
        const auto area = screen->availableGeometry();
        root->move(page == QLatin1String("overview") ? area.bottomRight() - QPoint(root->width() - 1, root->height() - 1)
                                                     : area.center() - QPoint(root->width() / 2, root->height() / 2));
      }
      root->raise();
      root->activateWindow();
      host::activateForCapture(root, documentBackground.get(), visibleCapture);
    }
    const auto captionStyle = value(QStringLiteral("--caption-style"));
    if (!captionStyle.isEmpty()) host::setCaptionStyle(root, captionStyle);
    // Main-window volume tabs are populated by the asynchronous first refresh.
    if (mainPage) selectBusinessTab();
    if (docs && page == QLatin1String("overlay")) {
      if (auto* table = root->findChild<QTableView*>(QStringLiteral("overlayFilesTable"))) table->selectRow(2);
    }
    if (page == QStringLiteral("system") && scenario == QLatin1String("raw"))
      if (auto* tabs = root->findChild<QTabWidget*>(QStringLiteral("systemInformationTabs"))) tabs->setCurrentIndex(1);
    const auto expand = value(QStringLiteral("--expand"));
    for (auto disclosures = root->findChildren<ui::Disclosure*>(); auto* disclosure : std::as_const(disclosures))
      if (expand == QLatin1String("all") || (!expand.isEmpty() && disclosure->objectName().contains(expand, Qt::CaseInsensitive)) ||
          (page == QLatin1String("review") &&
           (scenario == QLatin1String("horm-disable") || scenario == QLatin1String("horm-enable") || scenario == QLatin1String("full-commit") ||
            scenario == QLatin1String("storage-change") || scenario == QLatin1String("reset-clear") || scenario == QLatin1String("reset-preserve")) &&
           disclosure->objectName() == QLatin1String("changeCommandsDisclosure")))
        disclosure->setOpen(true);
    if (aboutFeedback) {
      auto* save = root->findChild<QPushButton*>(QStringLiteral("aboutSaveConfigButton"));
      if (!save) {
        finishPreview(3, root);
        return;
      }
      save->click();
      return;
    }
    const int toggles = value(QStringLiteral("--theme-toggle-count"), QStringLiteral("0")).toInt();
    for (int count = 0; count < toggles; ++count) ui::ThemeManager::instance().toggle();
    if (arguments.contains(QStringLiteral("--scroll-end"))) {
      QTimer::singleShot(100, root, [root] {
        for (auto bars = root->findChildren<QScrollBar*>(); auto* bar : std::as_const(bars))
          if (bar->isVisibleTo(root)) bar->setValue(bar->maximum());
      });
    }
    if (page == QStringLiteral("logs")) {
      if (auto* pages = root->findChild<presentation::PageProxyModel*>()) pages->goFirst();
      if (auto* table = root->findChild<QTableView*>(); table && table->model() && table->model()->rowCount() > 5) table->selectRow(5);
    }
    if (!value(QStringLiteral("--select-row")).isEmpty()) {
      for (auto lists = root->findChildren<QListView*>(); auto* list : std::as_const(lists))
        if (dynamic_cast<ui::PathEntryListView*>(list) && list->isVisibleTo(root) && list->model()) {
          list->setCurrentIndex(list->model()->index(value(QStringLiteral("--select-row")).toInt(), 0));
          break;
        }
    }
    if (control.isEmpty()) return;
    for (auto candidates = root->findChildren<QWidget*>(control); auto* candidate : std::as_const(candidates))
      if (candidate->isVisibleTo(root)) {
        target = candidate;
        break;
      }
    if (!target && control == QLatin1String("captionMaximize"))
      for (auto buttons = root->findChildren<QAbstractButton*>(); auto* button : std::as_const(buttons))
        if (host::isMaximizeButton(button)) {
          target = button;
          break;
        }
    if (!target && control == QLatin1String("languageMenu"))
      for (auto buttons = root->findChildren<QToolButton*>(); auto* button : std::as_const(buttons))
        if (button->defaultAction() && button->defaultAction()->text() == ui::I18n::tr("Language")) {
          target = button;
          break;
        }
    if (!target) {
      finishPreview(3, root);
      return;
    }
    if (controlState == QLatin1String("context") || controlState == QLatin1String("window-menu")) {
      QWidget* receiver = target;
      QPoint local = target->rect().center();
      if (auto* view = qobject_cast<QAbstractItemView*>(target); view && view->model()) {
        receiver = view->viewport();
        const auto index = view->model()->index(value(QStringLiteral("--context-row"), QStringLiteral("0")).toInt(), 0);
        if (index.isValid()) {
          view->scrollTo(index);
          local = view->visualRect(index).center();
        }
      }
      if (!interactive) {
        captureTimer.stop();
        QTimer::singleShot(100, &application, [&, rootPtr = QPointer<QWidget>(root)] {
          auto* popup = qobject_cast<QMenu*>(QApplication::activePopupWidget());
          if (!popup) {
            finishPreview(5, rootPtr.data());
            return;
          }
          bool artifactsOk = popup->grab().save(output);
          captureComplete = true;
          QJsonArray commands;
          for (auto actions = popup->actions(); const auto* action : std::as_const(actions))
            if (!action->isSeparator())
              commands.append(QJsonObject{{"text", action->text()}, {"icon", !action->icon().isNull()}, {"enabled", action->isEnabled()}});
          const QString menuManifest = output + QStringLiteral(".menu.json");
          const auto metrics = value(QStringLiteral("--metrics"));
          if (!metrics.isEmpty() && QFileInfo(metrics).absoluteFilePath().compare(QFileInfo(menuManifest).absoluteFilePath(), Qt::CaseInsensitive) == 0) {
            artifactsOk = false;
          } else {
            artifactsOk = writeBytes(menuManifest, QJsonDocument(commands).toJson()) && artifactsOk;
            if (!metrics.isEmpty()) {
              QDir().mkpath(QFileInfo(metrics).absolutePath());
              artifactsOk = writeBytes(metrics, QJsonDocument(collectWidgetMetrics(popup)).toJson()) && artifactsOk;
            }
          }
          popup->close();
          finishPreview(artifactsOk ? 0 : 1, rootPtr.data());
        });
      }
      if (controlState == QLatin1String("window-menu"))
        ui::showWindowMenu(root, target->mapToGlobal(local));
      else {
        QContextMenuEvent context(QContextMenuEvent::Mouse, local, receiver->mapToGlobal(local));
        QApplication::sendEvent(receiver, &context);
      }
      return;
    }
    if (controlState == QStringLiteral("keyboard")) {
      QKeyEvent key(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
      QApplication::sendEvent(root, &key);
      target->setFocus(Qt::OtherFocusReason);
    }
    if (controlState == QStringLiteral("disabled")) target->setEnabled(false);
    if (controlState == QStringLiteral("select-all")) {
      target->setFocus(Qt::OtherFocusReason);
      if (auto* text = qobject_cast<QTextEdit*>(target))
        text->selectAll();
      else if (auto* plainText = qobject_cast<QPlainTextEdit*>(target))
        plainText->selectAll();
      else if (auto* label = qobject_cast<QLabel*>(target))
        label->setSelection(0, static_cast<int>(label->text().size()));
    }
    if (controlState == QStringLiteral("hover") || controlState == QStringLiteral("pressed")) QCursor::setPos(target->mapToGlobal(target->rect().center()));
    if (controlState == QStringLiteral("pressed")) {
      if (auto* button = qobject_cast<QAbstractButton*>(target)) button->setDown(true);
    }
    if (controlState == QStringLiteral("popup")) {
      const QPointF local = target->rect().center();
      const QPointF global = target->mapToGlobal(local.toPoint());
      QCursor::setPos(global.toPoint());
      QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(target, &press);
      if (auto* popup = QApplication::activePopupWidget()) {
        QMouseEvent release(QEvent::MouseButtonRelease, popup->mapFromGlobal(global.toPoint()), global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(popup, &release);
      }
    }
  });
  if (interactive) {
    if (mainPage && window) {
      auto* notice = ui::I18n::text(new QLabel(window.get()), [] { return ui::I18n::tr("Simulation mode · UWF changes are kept in memory only"); });
      window->statusBar()->addPermanentWidget(notice);
    }
    const auto visiblePreview = [&]() -> QWidget* {
      auto* preview = QApplication::activePopupWidget();
      if (!preview) preview = QApplication::activeModalWidget();
      if (!preview && !blocking) preview = root;
      return preview && preview->isVisible() ? preview : nullptr;
    };
    if (!output.isEmpty())
      QTimer::singleShot(2500, &application, [&] {
        auto* preview = visiblePreview();
        if (!preview || !preview->grab().save(output)) {
          qCritical("The interactive preview screenshot could not be captured.");
          captureResult = 1;
          application.exit(captureResult);
        }
      });
    const bool smokeTest = arguments.contains(QStringLiteral("--smoke-test"));
    bool smokeVerified = false;
    if (smokeTest)
      QTimer::singleShot(4000, &application, [&] {
        auto* preview = visiblePreview();
        if (!preview) {
          qCritical("The preview smoke test found no visible target window.");
          captureResult = 10;
          application.exit(captureResult);
          return;
        }
        QJsonObject tabs;
        for (auto children = preview->findChildren<QTabWidget*>(); const auto* child : std::as_const(children))
          if (!child->objectName().isEmpty()) tabs.insert(child->objectName(), child->currentIndex());
        QJsonObject disclosures;
        for (auto children = preview->findChildren<ui::Disclosure*>(); const auto* child : std::as_const(children))
          if (!child->objectName().isEmpty()) disclosures.insert(child->objectName(), child->isOpen());
        const QJsonObject evidence{{QStringLiteral("visible"), preview->isVisible()}, {QStringLiteral("modal"), preview->isModal()},
                                   {QStringLiteral("title"), preview->windowTitle()}, {QStringLiteral("width"), preview->width()},
                                   {QStringLiteral("height"), preview->height()},     {QStringLiteral("tabs"), tabs},
                                   {QStringLiteral("disclosures"), disclosures}};
        std::fprintf(stdout, "Preview smoke evidence: %s\n", QJsonDocument(evidence).toJson(QJsonDocument::Compact).constData());
        std::fflush(stdout);
        smokeVerified = true;
        if (blocking && !preview->close()) captureResult = 11;
        application.exit(captureResult);
      });
    const auto result = application.exec();
    return smokeTest && !smokeVerified ? 10 : result;
  }
  QElapsedTimer foregroundTimer;
  bool foregroundSettled = false;
  captureTimer.setSingleShot(true);
  QObject::connect(&captureTimer, &QTimer::timeout, &application, [&] {
    if (blocking || aboutFeedback || applyProgress) root = QApplication::activeModalWidget();
    if (!root && applyProgress) root = panel.get();
    if (!root) {
      finishPreview(4);
      return;
    }
    if (!visibleCapture && (docs || arguments.contains(QStringLiteral("--require-foreground"))) && !host::isForeground(root)) {
      foregroundSettled = false;
      if (!foregroundTimer.isValid()) foregroundTimer.start();
      if (foregroundTimer.elapsed() > 10000) {
        finishPreview(7, root);
        return;
      }
      captureTimer.start(250);
      return;
    }
    if (!visibleCapture && (docs || arguments.contains(QStringLiteral("--require-foreground"))) && !foregroundSettled) {
      foregroundSettled = true;
      auto* screen = root->screen() ? root->screen() : application.primaryScreen();
      if (target && controlState == QLatin1String("hover"))
        QCursor::setPos(target->mapToGlobal(target->rect().center()));
      else if (screen)
        QCursor::setPos(screen->availableGeometry().topLeft());
      captureTimer.start(value(QStringLiteral("--settle-delay"), QStringLiteral("250")).toInt());
      return;
    }
    bool artifactsOk = true;
    const auto metrics = value(QStringLiteral("--metrics"));
    if (!metrics.isEmpty()) {
      QJsonArray widgets = collectWidgetMetrics(root);
      if (!stagingRecoveryEvidence.isEmpty()) {
        stagingRecoveryEvidence.insert(QStringLiteral("after"), stagingTabEvidence());
        stagingRecoveryEvidence.insert(QStringLiteral("class"), QStringLiteral("PreviewEvidence"));
        stagingRecoveryEvidence.insert(QStringLiteral("name"), QStringLiteral("stagingRecoveryEvidence"));
        widgets.append(stagingRecoveryEvidence);
      }
      if (reviewModel && panel) {
        using Scope = app::ConfigurationScriptScope;
        const auto* tabs = panel->findChild<QTabWidget*>(QStringLiteral("reviewTabs"));
        const bool next = tabs && tabs->currentIndex() == 1;
        const auto scope = next ? Scope::NextConfiguration : Scope::PendingChanges;
        QJsonArray commands;
        for (const auto& command : reviewModel->exportCommands(scope)) commands.append(QString::fromStdString(app::renderUwfmgrCommand(command)));
        auto* editor = panel->findChild<QTextEdit*>(next ? QStringLiteral("configurationCommandPreview") : QStringLiteral("changeCommandPreview"));
        bool exportEnabled = false;
        const auto exportButtons = panel->findChildren<QPushButton*>();
        for (const auto* button : std::as_const(exportButtons))
          if (button->text() == ui::I18n::tr("Export commands")) exportEnabled = button->isEnabled();
        widgets.append(QJsonObject{{"class", "PreviewEvidence"},
                                   {"name", "reviewExportEvidence"},
                                   {"scope", next ? "NextConfiguration" : "PendingChanges"},
                                   {"commands", commands},
                                   {"commandCount", static_cast<int>(commands.size())},
                                   {"pendingCommandCount", static_cast<int>(reviewModel->changeCommandCount())},
                                   {"exportEnabled", exportEnabled},
                                   {"modelExportEnabled", reviewModel->canExport(scope)},
                                   {"restriction", reviewModel->exportRestrictionText(scope)},
                                   {"previewText", editor ? editor->toPlainText() : QString{}}});
      }
      QDir().mkpath(QFileInfo(metrics).absolutePath());
      const bool metricsOk = writeBytes(metrics, QJsonDocument(widgets).toJson());
      artifactsOk = metricsOk && artifactsOk;
    }
    if (arguments.contains(QStringLiteral("--dump-material"))) {
      const auto material = host::materialProperties(root);
      artifactsOk = writeBytes(output + QStringLiteral(".material.json"), QJsonDocument(material).toJson()) && artifactsOk;
      artifactsOk = root->grab().save(output + QStringLiteral(".qt-layer.png")) && artifactsOk;
    }
    // QWidget::grab paints the widget tree alone and omits DWM materials.
    // Capture this window's composited pixels when reviewing native backdrops.
    QImage capture;
    if (docs) {
      auto* screen = root->screen() ? root->screen() : application.primaryScreen();
      if (!screen) {
        finishPreview(4, root);
        return;
      }
      if (page == QLatin1String("overview")) {
        const auto area = screen->availableGeometry();
        root->move(area.bottomRight() - QPoint(root->width() - 1, root->height() - 1));
        const bool taskbarConfirmed = host::taskbarPresented();
        if (!taskbarConfirmed) {
          finishPreview(8, root);
          return;
        }
      }
      host::flushCompositor();
      QRect documentBounds(root->mapToGlobal(QPoint()), root->size());
      if (page == QLatin1String("overview")) documentBounds.setBottomRight(screen->geometry().bottomRight());
      const auto origin = documentBounds.topLeft() - screen->geometry().topLeft();
      capture = screen->grabWindow(0, origin.x(), origin.y(), documentBounds.width(), documentBounds.height()).toImage();
    } else if (ui::isSystemBackdropRequested(root) && host::isForeground(root)) {
      auto* screen = root->screen() ? root->screen() : application.primaryScreen();
      if (screen) {
        const QPoint origin = root->mapToGlobal(QPoint()) - screen->geometry().topLeft();
        capture = screen->grabWindow(0, origin.x(), origin.y(), root->width(), root->height()).toImage();
      } else {
        capture = root->grab().toImage();
      }
    } else {
      capture = root->grab().toImage();
    }
    const qreal scale = docs || arguments.contains(QStringLiteral("--native-scale")) ? capture.devicePixelRatio() : 1.0;
    if (!docs && scale == 1.0) {
      capture = capture.scaled(root->size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
      capture.setDevicePixelRatio(1);
    }
    QRect bounds = root->rect();
    if (target && !arguments.contains(QStringLiteral("--full-frame"))) {
      bounds = QRect(target->mapTo(root, QPoint()), target->size()).adjusted(-12, -12, 12, 12);
      if (auto* popup = QApplication::activePopupWidget(); popup && controlState == QStringLiteral("popup")) {
        const QRect popupBounds(root->mapFromGlobal(popup->mapToGlobal(QPoint())), popup->size());
        QPainter composite(&capture);
        composite.drawImage(popupBounds, popup->grab().toImage());
        bounds = bounds.united(popupBounds.adjusted(-12, -12, 12, 12));
      }
    }
    const QRect crop(qRound(bounds.x() * scale), qRound(bounds.y() * scale), qRound(bounds.width() * scale), qRound(bounds.height() * scale));
    const bool saved = (docs ? capture : capture.copy(crop.intersected(capture.rect()))).save(output);
    if (docs && saved) {
      if (const auto* screen = root->screen() ? root->screen() : application.primaryScreen()) {
        const QJsonObject environment{{"platform", QGuiApplication::platformName()},
                                      {"screen", screen->name()},
                                      {"screenWidth", screen->geometry().width()},
                                      {"screenHeight", screen->geometry().height()},
                                      {"dpr", capture.devicePixelRatio()},
                                      {"pixelWidth", capture.width()},
                                      {"pixelHeight", capture.height()},
                                      {"windowWidth", root->width()},
                                      {"windowHeight", root->height()}};
        artifactsOk = writeBytes(output + QStringLiteral(".screen.json"), QJsonDocument(environment).toJson()) && artifactsOk;
      }
    }
    captureResult = (saved && artifactsOk) ? 0 : 1;
    captureComplete = true;
    if (arguments.contains(QStringLiteral("--interactive"))) {
      if (arguments.contains(QStringLiteral("--repeat-capture"))) captureTimer.start(1000);
      return;
    }
    if (!blocking || aboutPage)
      application.exit(captureResult);
    else if (!power || scenario != QStringLiteral("staging")) {
      if (auto* dialog = qobject_cast<QDialog*>(root)) dialog->reject();
    }
  });
  const int progressAge =
      applyProgress ? value(QStringLiteral("--progress-age"), scenario == QLatin1String("apply-long") ? QStringLiteral("1800") : QStringLiteral("400")).toInt()
                    : 0;
  captureTimer.start(std::max({waitForLoad ? 1500 : 500, captureDelay + 250, progressAge + 100}));
  return application.exec();
}
