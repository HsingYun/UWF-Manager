// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)

#include "composition/desktop/DesktopApplication.h"

#include <QApplication>
#include <QCoreApplication>
#include <QIcon>
#include <QScopeGuard>
#include <QThreadPool>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

#include "application/settings/UserConfig.h"
#include "application/startup/StartupOptions.h"
#include "composition/desktop/WindowsDesktopComposition.h"
#include "foundation/logging/Log.h"
#include "infrastructure/windows/compatibility/SystemCheck.h"
#include "infrastructure/windows/process/SecureSingleInstance.h"
#include "infrastructure/windows/security/TokenSecurity.h"
#include "infrastructure/windows/settings/IniUserConfig.h"
#include "presentation/appearance/I18n.h"
#include "presentation/appearance/ThemeManager.h"
#include "presentation/viewmodels/common/AsyncTask.h"
#include "presentation/views/shell/MainWindow.h"

namespace uwf::composition {

namespace {

std::optional<int> acquireSingleInstance(windows::SecureSingleInstance& singleInstance, const app::StartupOptions& options) {
  // Forward activation before system checks and UI initialization.
  const auto acquireResult = singleInstance.acquire(options.initialCommand());
  if (acquireResult == windows::SecureSingleInstance::AcquireResult::ForwardedExisting) {
    UWF_LOG_I("main") << "startup command forwarded to existing instance: command=" << static_cast<int>(options.initialCommand());
    return EXIT_SUCCESS;
  }
  if (acquireResult == windows::SecureSingleInstance::AcquireResult::Unprotected) {
    UWF_LOG_W("main") << "single-instance server unavailable: error=" << singleInstance.errorString().toStdString();
  }
  if (acquireResult == windows::SecureSingleInstance::AcquireResult::ExistingUnacknowledged) {
    UWF_LOG_W("main") << "existing instance did not acknowledge startup: error=" << singleInstance.errorString().toStdString();
    return EXIT_FAILURE;
  }
  return std::nullopt;
}

void initializeUserInterface(const app::UserConfig& config) {
  uwf::ui::I18n::instance().applyStartupLanguage(config.language);

  // Apply preferences before window creation to avoid a theme/language flash.
  // Runtime menu changes do not rewrite the user-maintained configuration.
  uwf::ui::ThemeManager::instance().applyStartupTheme(config.theme, systemThemePreferences());
}

windows::SystemCheckResult checkRuntimeEnvironment() {
  // Unsupported Windows editions enter compatibility mode rather than blocking startup.
  const auto check = windows::runSystemChecks();
  const bool elevated = windows::isCurrentProcessElevatedAdministratorCached();
  switch (check.status) {
    case windows::CheckStatus::UnsupportedSystem:
      UWF_LOG_W("main") << "unsupported Windows edition: mode=compatibility product=" << check.productName << " edition=" << check.editionId
                        << " elevated=" << elevated;
      break;
    case windows::CheckStatus::Ok:
      UWF_LOG_I("main") << "system check completed: product=" << check.productName << " edition=" << check.editionId << " elevated=" << elevated;
      break;
  }

  if (!elevated) {
    UWF_LOG_I("main") << "process is not elevated: mode=read-only";
  }
  return check;
}

void presentMainWindow(ui::MainWindow& window, windows::SecureSingleInstance& singleInstance, const app::StartupOptions& options) {
  QObject::connect(&singleInstance, &windows::SecureSingleInstance::activationRequested, &window, &uwf::ui::MainWindow::raiseToFront);
  switch (options.mode) {
    case app::StartupMode::Interactive:
      UWF_LOG_I("main") << "startup mode selected: mode=interactive presentation=main-window";
      window.show();
      break;
    case app::StartupMode::Quiet:
      UWF_LOG_I("main") << "startup mode selected: mode=quiet presentation=system-tray";
      window.startInTray();
      break;
    case app::StartupMode::Service:
    case app::StartupMode::Console:
      throw std::logic_error("non-UI startup mode reached the desktop dispatcher");
  }
  singleInstance.enableCommandNotifications();
}

}  // namespace

void prepareDesktopApplication() { QApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough); }

void configureCoreApplication(QCoreApplication& application) {
  application.setApplicationName(QStringLiteral("UWF Manager"));
  application.setOrganizationName(QStringLiteral("UWF"));
}

void configureDesktopApplication(QApplication& application) {
  configureCoreApplication(application);
  application.setWindowIcon(QIcon(QStringLiteral(":/icons/app.svg")));
}

int runDesktopApplication(int argc, char* argv[], const app::StartupOptions& options) {
  prepareDesktopApplication();
  QApplication application(argc, argv);
  configureDesktopApplication(application);
  // Reserve headroom above the 2-slot overlay enumeration concurrency cap so
  // usage polling and manual refreshes never starve on 2-core systems.
  if (auto* pool = QThreadPool::globalInstance(); pool && pool->maxThreadCount() < 4) pool->setMaxThreadCount(4);
  windows::SecureSingleInstance singleInstance;
  if (const auto forwardedExitCode = acquireSingleInstance(singleInstance, options)) return *forwardedExitCode;

  UWF_LOG_I("main") << "application started: pid=" << QCoreApplication::applicationPid();
  struct Startup {
    app::UserConfig config;
    windows::CheckStatus status;
    DesktopRuntime runtime;
  };
  std::optional<DesktopRuntime> runtime;
  std::unique_ptr<ui::MainWindow> window;
  std::exception_ptr startupError;
  presentation::AsyncTask initialization;
  // Stop single-instance IPC and drain detached global thread-pool work before
  // runtime, single-instance, or QApplication teardown.
  const auto drainBackgroundWork = qScopeGuard([&] {
    singleInstance.stop();
    initialization.cancel();
    window.reset();
    if (auto* pool = QThreadPool::globalInstance()) {
      pool->clear();
      pool->waitForDone();
    }
  });
  initialization.start(
      [directory = QCoreApplication::applicationDirPath()](const std::stop_token stop) {
        return Startup{windows::readIniUserConfig(directory), checkRuntimeEnvironment().status, systemDesktopRuntime(stop)};
      },
      [&](presentation::AsyncResult<Startup> response) {
        try {
          if (const auto* error = std::get_if<std::exception_ptr>(&response)) std::rethrow_exception(*error);
          auto startup = std::get<Startup>(std::move(response));
          const auto uiStartedAt = std::chrono::steady_clock::now();
          initializeUserInterface(startup.config);
          runtime.emplace(std::move(startup.runtime));
          const ui::MainWindowStartup preferences{startup.status == windows::CheckStatus::UnsupportedSystem, startup.config.hubVisible};
          window = std::make_unique<ui::MainWindow>(systemMainWindowServices(*runtime), preferences);
          presentMainWindow(*window, singleInstance, options);
          const auto uiElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - uiStartedAt).count();
          UWF_LOG_I("main") << "desktop UI initialized: elapsedMs=" << uiElapsedMs;
        } catch (...) {
          startupError = std::current_exception();
          application.exit(EXIT_FAILURE);
        }
      });
  const int exitCode = application.exec();
  if (startupError) std::rethrow_exception(startupError);
  return exitCode;
}

}  // namespace uwf::composition
