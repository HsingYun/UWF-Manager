// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <memory>

#include "application/commit/contracts/CommitTraversalSource.h"
#include "application/diagnostics/contracts/LogSource.h"
#include "application/diagnostics/contracts/SystemInformationSource.h"
#include "application/enhanced/contracts/EnhancedModeAgentConnection.h"
#include "application/enhanced/contracts/EnhancedModeServiceControl.h"
#include "application/files/contracts/FileBrowser.h"
#include "application/files/contracts/TextFileIo.h"
#include "application/overlay/contracts/OverlayFilesTypes.h"
#include "application/overlay/contracts/OverlayMaintenance.h"
#include "application/overlay/files/OverlayFilesQueryManager.h"
#include "application/power/PowerCoordinator.h"
#include "application/registry/contracts/RegistryBrowser.h"
#include "application/state/contracts/ApplicationStateSource.h"
#include "application/uwf/contracts/UwfMaintenanceRepository.h"
#include "application/volumes/contracts/VolumeRepository.h"
#include "domain/uwf/contracts/Backend.h"
#include "presentation/dialogs/FileDialogProvider.h"
#include "presentation/viewmodels/common/ViewModelFactory.h"
#include "presentation/views/shell/MainWindow.h"
#include "presentation/views/shell/WindowWorkflowFactory.h"

namespace uwf::composition {
// The host resolves these injected services once; factories retain them without service lookup.
struct DesktopPlatformPorts {
  std::shared_ptr<const app::VolumeRepository> volumes;
  std::shared_ptr<const app::FileBrowser> files;
  std::shared_ptr<const app::CommitTraversalSource> traversal;
  std::shared_ptr<const app::RegistryBrowser> registry;
  std::shared_ptr<const app::SystemInformationSource> systemInformation;
  std::shared_ptr<app::LogSource> log;
  std::shared_ptr<ui::dialogs::FileDialogProvider> fileDialogs;
  std::function<void(const QString&)> revealFile;
  app::TextFileReader readText;
  app::TextFileWriter writeText;
  app::TextFileCreator createText;
  QString applicationDirectory;
  app::OverlayMaintenanceReadOnlyPorts maintenanceObservations{};
  bool taskbarHubSupported = false;
};

using EnhancedModeAgentFactory = std::function<std::shared_ptr<app::EnhancedModeAgentConnection>()>;

struct CommitDispatcherConfig {
  std::shared_ptr<app::UwfMaintenanceRepository> repository;
  std::function<void()> onCommitExecuted{};
  std::shared_ptr<const app::CommitTraversalSource> traversal;
  app::TextFileWriter writeText;
  std::shared_ptr<ui::dialogs::FileDialogProvider> fileDialogs;
  QWidget* parent = nullptr;
  presentation::CommitDispatcher::ActivityChanged activityChanged{};
};

struct MainWindowServicesConfig {
  std::shared_ptr<compat::Uwf> system;
  app::ApplicationStateSource* state = nullptr;
  std::shared_ptr<app::FileStagingStore> staging;
  DesktopPlatformPorts ports;
  std::shared_ptr<app::EnhancedModeServiceControl> enhancedMode{};
  EnhancedModeAgentFactory agentFactory{};
  std::shared_ptr<app::OverlayFilesQueryManager> overlayFileQueries{};
};

std::shared_ptr<presentation::ViewModelFactory> createViewModelFactory(std::shared_ptr<compat::Uwf> system, DesktopPlatformPorts ports,
                                                                       app::OverlayFileLoader overlayFiles = {},
                                                                       std::shared_ptr<app::OverlayFilesQueryManager> overlayFileQueries = {});

[[nodiscard]] std::unique_ptr<app::PowerCoordinator> createPowerCoordinator(app::PowerServices services, QWidget* parentWindow, QObject* parent = nullptr);

[[nodiscard]] std::unique_ptr<presentation::CommitDispatcher> createCommitDispatcher(CommitDispatcherConfig config);

ui::MainWindowServices mainWindowServices(MainWindowServicesConfig config);
}  // namespace uwf::composition
