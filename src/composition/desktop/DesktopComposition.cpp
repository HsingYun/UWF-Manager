// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "composition/desktop/DesktopComposition.h"

#include <QCoreApplication>
#include <stdexcept>
#include <utility>

#include "application/configuration/execution/ConfigurationExecutor.h"
#include "application/enhanced/EnhancedModeManager.h"
#include "application/settings/UserConfig.h"
#include "application/staging/editing/FileStagingEditor.h"
#include "application/uwf/adapters/UwfCall.h"
#include "application/uwf/adapters/UwfConfigurationRepository.h"
#include "application/uwf/adapters/UwfMaintenanceRepositoryFactory.h"
#include "application/uwf/adapters/UwfOverlayMaintenance.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "presentation/appearance/I18n.h"
#include "presentation/viewmodels/configuration/ApplyPlanViewModel.h"
#include "presentation/viewmodels/configuration/ImportViewModel.h"
#include "presentation/viewmodels/configuration/OverlayMaintenanceViewModel.h"
#include "presentation/viewmodels/diagnostics/LogViewModel.h"
#include "presentation/viewmodels/diagnostics/SystemInformationViewModel.h"
#include "presentation/viewmodels/enhanced/EnhancedModeViewModel.h"
#include "presentation/viewmodels/overlay/OverlayFilesViewModel.h"
#include "presentation/viewmodels/overlay/OverlayViewModel.h"
#include "presentation/viewmodels/registry/RegistryPickerViewModel.h"
#include "presentation/viewmodels/settings/UserConfigExportViewModel.h"
#include "presentation/viewmodels/staging/FileStagingViewModel.h"
#include "presentation/views/commit/CommitInteractionAdapter.h"
#include "presentation/views/power/PowerInteractionAdapter.h"

namespace uwf::composition {
namespace {

void validateDesktopPlatformPorts(const DesktopPlatformPorts& ports) {
  if (!ports.volumes || !ports.files || !ports.traversal || !ports.registry || !ports.systemInformation || !ports.log || !ports.fileDialogs ||
      !ports.revealFile || !ports.readText || !ports.writeText || !ports.createText)
    throw std::invalid_argument("desktop platform ports must be supplied explicitly");
  static_cast<void>(app::userConfigPath(ports.applicationDirectory));
}

std::shared_ptr<const DesktopPlatformPorts> validatedPorts(DesktopPlatformPorts ports) {
  validateDesktopPlatformPorts(ports);
  return std::make_shared<const DesktopPlatformPorts>(std::move(ports));
}

class ApplicationViewModelFactory final : public presentation::ViewModelFactory {
 public:
  ApplicationViewModelFactory(std::shared_ptr<compat::Uwf> system, std::shared_ptr<const DesktopPlatformPorts> ports, app::OverlayFileLoader loader,
                              std::shared_ptr<app::OverlayFilesQueryManager> overlayFileQueries)
      : m_system(std::move(system)), m_ports(std::move(ports)), m_overlayFiles(std::move(overlayFileQueries)) {
    m_maintenance = app::uwfOverlayMaintenance(m_system, m_ports->volumes, m_ports->maintenanceObservations);
    if (!m_overlayFiles) {
      if (!loader)
        loader = [system = m_system](const QString& volumeGuid, std::stop_token stop) { return app::loadUwfOverlayFiles(*system, volumeGuid, stop); };
      m_overlayFiles = std::make_shared<app::OverlayFilesQueryManager>(std::move(loader));
      if (auto* app = QCoreApplication::instance())
        QObject::connect(app, &QCoreApplication::aboutToQuit, m_overlayFiles.get(), &app::OverlayFilesQueryManager::shutdown);
    }
  }
  std::shared_ptr<presentation::SystemInformationViewModel> systemInformation() override {
    return std::make_shared<presentation::SystemInformationViewModel>(m_ports->systemInformation);
  }
  std::shared_ptr<presentation::ImportViewModel> importCommands() override {
    return std::make_shared<presentation::ImportViewModel>(m_ports->readText, QString::fromStdString(m_ports->volumes->systemDrive()));
  }
  std::shared_ptr<presentation::LogViewModel> log() override { return std::make_shared<presentation::LogViewModel>(m_ports->log); }
  std::shared_ptr<presentation::UserConfigExportViewModel> userConfigExport() override {
    return std::make_shared<presentation::UserConfigExportViewModel>(m_ports->applicationDirectory, m_ports->createText);
  }
  std::shared_ptr<presentation::FileStagingViewModel> fileStaging(QString driveLetter, app::FileStagingDraft& draft, app::FileStagingConflictPolicy* conflicts,
                                                                  const app::FileStagingScope& scope) override {
    return std::make_shared<presentation::FileStagingViewModel>(
        std::make_shared<app::FileStagingEditor>(std::move(driveLetter), draft, m_ports->traversal, conflicts, scope));
  }
  std::shared_ptr<presentation::ApplyPlanViewModel> applyPlan(app::ConfigurationPlan plan, std::shared_ptr<app::FileStagingDraft> staging) override {
    return std::make_shared<presentation::ApplyPlanViewModel>(
        std::move(plan), std::make_shared<app::ConfigurationExecutor>(app::uwfConfigurationRepository(m_system, std::move(staging)), m_maintenance),
        m_ports->writeText);
  }
  std::shared_ptr<presentation::EnhancedModeViewModel> enhancedMode(std::shared_ptr<app::EnhancedModeActions> actions) override {
    auto model = std::make_shared<presentation::EnhancedModeViewModel>(std::move(actions));
    QObject::connect(&ui::I18n::events(), &ui::LanguageEvents::changed, model.get(), &presentation::EnhancedModeViewModel::retranslate);
    return model;
  }
  std::shared_ptr<presentation::OverlayViewModel> overlay() override {
    return std::make_shared<presentation::OverlayViewModel>(app::uwfOverlayUsageReader(m_system));
  }
  std::shared_ptr<presentation::OverlayFilesViewModel> overlayFiles(const QString& driveLetter, const QString& volumeGuid) override {
    return std::make_shared<presentation::OverlayFilesViewModel>(driveLetter, volumeGuid, m_overlayFiles, m_ports->writeText);
  }
  std::shared_ptr<presentation::RegistryPickerViewModel> registryPicker(presentation::RegistryPickerViewModel::Mode mode) override {
    return std::make_shared<presentation::RegistryPickerViewModel>(mode, m_ports->registry);
  }
  std::shared_ptr<presentation::OverlayMaintenanceViewModel> overlayMaintenance(std::shared_ptr<app::OverlayMaintenanceEditor> editor = {}) override {
    return std::make_shared<presentation::OverlayMaintenanceViewModel>(m_maintenance,
                                                                       editor ? std::move(editor) : std::make_shared<app::OverlayMaintenanceEditor>());
  }

 private:
  std::shared_ptr<compat::Uwf> m_system;
  std::shared_ptr<const DesktopPlatformPorts> m_ports;
  std::shared_ptr<app::OverlayMaintenanceActions> m_maintenance;
  std::shared_ptr<app::OverlayFilesQueryManager> m_overlayFiles;
};

class ApplicationWindowWorkflowFactory final : public ui::WindowWorkflowFactory {
 public:
  ApplicationWindowWorkflowFactory(std::shared_ptr<compat::Uwf> system, app::ApplicationStateSource& state, std::shared_ptr<app::FileStagingStore> store,
                                   std::shared_ptr<app::EnhancedModeServiceControl> enhancedMode, EnhancedModeAgentFactory agentFactory,
                                   std::shared_ptr<const DesktopPlatformPorts> ports)
      : m_system(std::move(system)),
        m_repository(app::uwfMaintenanceRepository(m_system)),
        m_state(state),
        m_store(std::move(store)),
        m_enhancedMode(std::move(enhancedMode)),
        m_agentFactory(std::move(agentFactory)),
        m_ports(std::move(ports)) {
    if (!m_store) throw std::invalid_argument("a window requires a file staging store");
  }
  std::unique_ptr<presentation::MainWindowViewModel> mainWindow(std::shared_ptr<presentation::ViewModelFactory> models, const uint32_t totalRamMb,
                                                                QString systemDrive, QWidget* parent) override {
    if (!models) throw std::invalid_argument("a window requires a view model factory");
    std::unique_ptr<app::EnhancedModeSession> enhanced;
    if (m_enhancedMode) {
      if (!m_agentFactory) throw std::invalid_argument("an enhanced mode agent factory is required");
      auto actions = std::make_unique<app::EnhancedModeManager>(m_enhancedMode, m_repository);
      enhanced = std::make_unique<app::EnhancedModeSession>(std::move(actions), m_agentFactory());
    }
    auto power = createPowerCoordinator(
        {m_repository, m_store, m_ports->traversal, enhanced ? enhanced->preshutdownControlSource() : app::PreshutdownControlSource{}}, parent);
    auto model = std::make_unique<presentation::MainWindowViewModel>(
        m_state, presentation::MainWindowDependencies{
                     .staging = std::make_shared<app::FileStagingDraft>(m_store, m_ports->traversal),
                     .resolveDrive = [volumes = m_ports->volumes](const std::string& path) { return volumes->driveForPath(path); },
                     .files = m_ports->files,
                     .models = std::move(models),
                     .enhancedMode = std::move(enhanced),
                     .power = std::move(power),
                     .totalRamMb = totalRamMb,
                     .systemDrive = std::move(systemDrive),
                     .setServicingMode = [system = m_system](bool enabled, std::stop_token stop) { app::setUwfServicingMode(*system, enabled, stop); }});
    QObject::connect(&ui::I18n::events(), &ui::LanguageEvents::changed, model.get(), &presentation::MainWindowViewModel::retranslate);
    return model;
  }
  std::unique_ptr<presentation::CommitDispatcher> commit(std::function<void()> onCommitExecuted,
                                                         presentation::CommitDispatcher::ActivityChanged activityChanged, QWidget* parent) override {
    return createCommitDispatcher({.repository = m_repository,
                                   .onCommitExecuted = std::move(onCommitExecuted),
                                   .traversal = m_ports->traversal,
                                   .writeText = m_ports->writeText,
                                   .fileDialogs = m_ports->fileDialogs,
                                   .parent = parent,
                                   .activityChanged = std::move(activityChanged)});
  }

 private:
  std::shared_ptr<compat::Uwf> m_system;
  std::shared_ptr<app::UwfMaintenanceRepository> m_repository;
  app::ApplicationStateSource& m_state;
  std::shared_ptr<app::FileStagingStore> m_store;
  std::shared_ptr<app::EnhancedModeServiceControl> m_enhancedMode;
  EnhancedModeAgentFactory m_agentFactory;
  std::shared_ptr<const DesktopPlatformPorts> m_ports;
};

}  // namespace

std::shared_ptr<presentation::ViewModelFactory> createViewModelFactory(std::shared_ptr<compat::Uwf> system, DesktopPlatformPorts ports,
                                                                       app::OverlayFileLoader loader,
                                                                       std::shared_ptr<app::OverlayFilesQueryManager> overlayFileQueries) {
  return std::make_shared<ApplicationViewModelFactory>(std::move(system), validatedPorts(std::move(ports)), std::move(loader), std::move(overlayFileQueries));
}

std::unique_ptr<app::PowerCoordinator> createPowerCoordinator(app::PowerServices services, QWidget* parentWindow, QObject* parent) {
  return std::make_unique<app::PowerCoordinator>(std::move(services), ui::powerInteraction(parentWindow), parent);
}

std::unique_ptr<presentation::CommitDispatcher> createCommitDispatcher(CommitDispatcherConfig config) {
  if (!config.traversal || !config.writeText || !config.fileDialogs)
    throw std::invalid_argument("commit dispatch requires traversal, text writing, and file dialogs");
  auto interaction = ui::commitInteraction(config.parent, std::move(config.writeText), std::move(config.fileDialogs), std::move(config.onCommitExecuted));
  return std::make_unique<presentation::CommitDispatcher>(
      std::make_unique<app::CommitWorkflow>(std::move(config.repository), std::move(interaction), std::move(config.traversal)),
      std::move(config.activityChanged));
}

ui::MainWindowServices mainWindowServices(MainWindowServicesConfig config) {
  if (!config.state) throw std::invalid_argument("main window services require an application state source");
  const auto sharedPorts = validatedPorts(std::move(config.ports));
  return {std::make_shared<ApplicationViewModelFactory>(config.system, sharedPorts, app::OverlayFileLoader{}, std::move(config.overlayFileQueries)),
          std::make_shared<ApplicationWindowWorkflowFactory>(config.system, *config.state, std::move(config.staging), std::move(config.enhancedMode),
                                                             std::move(config.agentFactory), sharedPorts),
          sharedPorts->taskbarHubSupported, sharedPorts->fileDialogs, sharedPorts->revealFile};
}

}  // namespace uwf::composition
