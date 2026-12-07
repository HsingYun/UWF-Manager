// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "application/staging/contracts/FileStagingStore.h"
#include "application/state/contracts/ApplicationStateSource.h"
#include "composition/desktop/DesktopComposition.h"
#include "presentation/appearance/ThemeManager.h"
#include "presentation/views/shell/MainWindow.h"

namespace uwf::compat {
class Uwf;
}

namespace uwf::composition {
// Production Windows service resolution stays outside the injectable factories.
[[nodiscard]] ui::SystemThemePreferences systemThemePreferences();
[[nodiscard]] DesktopPlatformPorts systemDesktopPlatformPorts();
struct DesktopRuntime {
  std::shared_ptr<compat::Uwf> system;
  std::unique_ptr<app::ApplicationStateSource> stateSource;
  std::shared_ptr<app::FileStagingStore> staging;
};
[[nodiscard]] DesktopRuntime systemDesktopRuntime(std::stop_token stop);
[[nodiscard]] ui::MainWindowServices systemMainWindowServices(const DesktopRuntime& runtime);
}  // namespace uwf::composition
