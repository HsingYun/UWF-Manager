// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)

#include "composition/entry/Application.h"

#include <QApplication>
#include <QIcon>
#include <QScopeGuard>
#include <QStringList>
#include <cstdlib>
#include <exception>
#include <optional>

#include "application/execution/BackgroundWork.h"
#include "application/startup/StartupDispatch.h"
#include "application/startup/StartupOptions.h"
#include "composition/console/ConsoleApplication.h"
#include "composition/desktop/DesktopApplication.h"
#include "composition/desktop/WindowsDesktopComposition.h"
#include "composition/service/EnhancedModeServiceComposition.h"
#include "foundation/logging/Log.h"
#include "infrastructure/windows/console/ConsoleSession.h"
#include "infrastructure/windows/management/ManagementMta.h"
#include "infrastructure/windows/process/CrashHandler.h"
#include "infrastructure/windows/process/ProcessBootstrap.h"
#include "infrastructure/windows/process/UiElevation.h"
#include "infrastructure/windows/security/TokenSecurity.h"
#include "presentation/appearance/ThemeManager.h"
#include "presentation/views/commands/CommandOutputDialog.h"

namespace uwf::composition {

namespace {

template <class Command>
int runWithConsoleOutput(char* executable, Command command) {
  int count = 1;
  char* arguments[]{executable, nullptr};
  // Classify the inherited handles before ConsoleSession attaches to the parent console.
  if (windows::hasRedirectedConsoleOutput()) {
    QCoreApplication application(count, arguments);
    configureCoreApplication(application);
    return command(nullptr);
  }
  prepareDesktopApplication();
  QApplication application(count, arguments);
  configureDesktopApplication(application);
  ui::ThemeManager::instance().applyStartupTheme(std::nullopt, systemThemePreferences());
  return command(+[](const QString& title, const QString& text) {
    ui::CommandOutputDialog dialog(title, text);
    static_cast<void>(dialog.exec());
  });
}

int reportStartupFailure(char* executable, const QString& message) noexcept {
  try {
    return runWithConsoleOutput(executable, [&](ConsoleGraphicalOutput output) { return reportConsoleStartupFailure(message, output); });
  } catch (...) {
    return EXIT_FAILURE;
  }
}

}  // namespace

int runApplication(int argc, char* argv[]) {
  static char fallbackExecutable[] = "UWF";
  char* const executable = (argc > 0 && argv && argv[0] && argv[0][0] != '\0') ? argv[0] : fallbackExecutable;
  // Report classification failures through the console without constructing a window.
  bool consoleErrors = true;
  bool graphicalErrors = false;
  try {
    const auto arguments = windows::nativeStartupArguments();
    consoleErrors = !app::startupControlMode(arguments).has_value();
    const auto options = app::resolveStartupOptions(arguments, &windows::hasConsoleContext);
    consoleErrors = options.mode == app::StartupMode::Console;
    // Never show a modal MessageBoxW in Session 0 Service mode.
    graphicalErrors = options.mode == app::StartupMode::Interactive || options.mode == app::StartupMode::Quiet;
    windows::restrictDllSearchPath();
    windows::CrashHandler::install();
    windows::initializeProcessComSecurity();
    const auto shutdownMta = qScopeGuard([] { windows::shutdownManagementMta(); });
    app::setBackgroundThreadInitializer(&windows::CrashHandler::reserveCurrentThreadStack);
    return app::dispatchStartup(
        options,
        {.isElevated = &windows::isCurrentProcessElevatedAdministrator,
         .elevateUi = [&] { return windows::relaunchUiElevated(options.mode == app::StartupMode::Quiet); },
         .desktop = [&] { return runDesktopApplication(argc, argv, options); },
         .service = &runEnhancedModeService,
         .console = [&] { return runWithConsoleOutput(executable, [&](ConsoleGraphicalOutput output) { return runConsoleApplication(arguments, output); }); }});
  } catch (const std::exception& error) {
    UWF_LOG_E("main") << "fatal application error: error=" << error.what();
    const auto message = QString::fromUtf8(error.what());
    if (consoleErrors) return reportStartupFailure(executable, message);
    if (graphicalErrors) windows::showFatalStartupError(QStringLiteral("UWF Manager"), message);
  } catch (...) {
    UWF_LOG_E("main") << "fatal application error: error=non-standard-exception";
    const auto message = QStringLiteral("Application startup failed with an unknown error");
    if (consoleErrors) return reportStartupFailure(executable, message);
    if (graphicalErrors) windows::showFatalStartupError(QStringLiteral("UWF Manager"), message);
  }
  return EXIT_FAILURE;
}

}  // namespace uwf::composition
