// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "composition/desktop/WindowsDesktopComposition.h"

#include <QCoreApplication>
#include <chrono>
#include <exception>

#include "application/diagnostics/ProcessLogSource.h"
#include "application/execution/BackgroundWork.h"
#include "application/staging/persistence/DurableFileStagingStore.h"
#include "application/uwf/adapters/UwfApplicationStateSource.h"
#include "application/uwf/adapters/UwfMaintenanceRepositoryFactory.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "composition/desktop/DesktopComposition.h"
#include "composition/uwf/SystemUwf.h"
#include "foundation/logging/Log.h"
#include "infrastructure/windows/commit/WindowsCommitTraversalSource.h"
#include "infrastructure/windows/compatibility/WindowsVersion.h"
#include "infrastructure/windows/diagnostics/WindowsSystemInformationSource.h"
#include "infrastructure/windows/filesystem/WindowsTextFileIo.h"
#include "infrastructure/windows/filesystem/browsing/LocalFileBrowser.h"
#include "infrastructure/windows/ipc/EnhancedModeAgent.h"
#include "infrastructure/windows/overlay/WindowsOverlayMaintenanceObservations.h"
#include "infrastructure/windows/registry/WindowsRegistryBrowser.h"
#include "infrastructure/windows/security/TokenSecurity.h"
#include "infrastructure/windows/service/WindowsEnhancedModeServiceControl.h"
#include "infrastructure/windows/settings/WindowsThemePreferences.h"
#include "infrastructure/windows/shell/WindowsShell.h"
#include "infrastructure/windows/staging/RegistryFileStagingStore.h"
#include "infrastructure/windows/storage/WindowsVolumeRepository.h"
#include "presentation/views/files/FilePickerDialogFactory.h"
#include "presentation/views/shell/MainWindow.h"

namespace uwf::composition {

ui::SystemThemePreferences systemThemePreferences() { return {windows::preferredApplicationTheme, windows::preferredShellTheme}; }

namespace {
void revealFile(const QString& path) {
  (void)app::launchBackground([path](std::stop_token) {
    try {
      windows::shell::revealInExplorer(path);
    } catch (const std::exception& error) {
      UWF_LOG_W("shell") << "failed to reveal file in Explorer: error=" << error.what();
    } catch (...) {
      UWF_LOG_W("shell") << "failed to reveal file in Explorer: error=non-standard-exception";
    }
    return 0;
  });
}
}  // namespace

DesktopPlatformPorts systemDesktopPlatformPorts() {
  const auto files = windows::systemFileBrowser();
  auto result = DesktopPlatformPorts{windows::systemVolumeRepository(),
                                     files,
                                     windows::systemCommitTraversalSource(),
                                     windows::systemRegistryBrowser(),
                                     std::make_shared<windows::WindowsSystemInformationSource>(),
                                     std::make_shared<app::ProcessLogSource>(),
                                     ui::createFilePickerDialogs(files),
                                     revealFile,
                                     windows::readBoundedTextFile,
                                     windows::writeUtf8TextFile,
                                     windows::createUtf8TextFile,
                                     QCoreApplication::applicationDirPath()};
  result.maintenanceObservations = windows::windowsOverlayMaintenanceObservations(result.volumes);
  result.taskbarHubSupported = windows::windowsVersionInfo().family == app::WindowsFamily::Windows11;
  return result;
}

DesktopRuntime systemDesktopRuntime(const std::stop_token stop) {
  // Defer UWF capability probing and full state refresh to MainWindow::refresh()
  // unless startup durability reconciliation actually has staged files to commit.
  auto system = createSystemUwf({stop}, false);
  const bool elevated = windows::isCurrentProcessElevatedAdministratorCached();
  const auto volumes = windows::systemVolumeRepository();
  auto state = app::uwfApplicationStateSource(system, volumes, elevated);
  auto staging = std::make_shared<app::DurableFileStagingStore>(std::make_shared<windows::RegistryFileStagingStore>(), app::uwfMaintenanceRepository(system));
  if (elevated && !stop.stop_requested()) {
    try {
      const auto stagedEntries = staging->load();
      if (!stagedEntries.isEmpty()) {
        UWF_LOG_I("staging") << "startup durability check triggered: entries=" << stagedEntries.size();
        state->primeStartup(stop);
        if (state->observedUwfCapability() == app::UwfCapability::Available) {
          const auto startedAt = std::chrono::steady_clock::now();
          staging->reconcileDurability();
          const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startedAt).count();
          UWF_LOG_I("staging") << "startup durability reconciliation completed: elapsedMs=" << elapsedMs;
        } else {
          UWF_LOG_W("main") << "UWF unavailable: no backend provides filter state";
        }
      }
    } catch (const std::exception& error) {
      UWF_LOG_W("staging") << "file staging durability maintenance failed: error=" << error.what();
    } catch (...) {
      UWF_LOG_W("staging") << "file staging durability maintenance failed: error=non-standard-exception";
    }
  }
  return {std::move(system), std::move(state), std::move(staging)};
}

ui::MainWindowServices systemMainWindowServices(const DesktopRuntime& runtime) {
  return mainWindowServices({.system = runtime.system,
                             .state = runtime.stateSource.get(),
                             .staging = runtime.staging,
                             .ports = systemDesktopPlatformPorts(),
                             .enhancedMode = std::make_shared<windows::WindowsEnhancedModeServiceControl>(),
                             .agentFactory = windows::createEnhancedModeAgent});
}
}  // namespace uwf::composition
