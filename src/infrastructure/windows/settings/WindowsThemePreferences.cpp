// SPDX-License-Identifier: GPL-3.0-or-later
#include "infrastructure/windows/settings/WindowsThemePreferences.h"

#include <exception>
#include <string_view>

#include "foundation/logging/Log.h"
#include "infrastructure/windows/registry/RegistryKey.h"

namespace uwf::windows {
namespace {
app::Theme readTheme(const std::string_view value) noexcept {
  try {
    const auto light = regkey::readDword(R"(HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)", value);
    return light.value_or(0) == 0 ? app::Theme::Dark : app::Theme::Light;
  } catch (const std::exception& error) {
    UWF_LOG_W("theme") << "failed to read " << value << ": " << error.what();
  } catch (...) {
    UWF_LOG_W("theme") << "failed to read " << value;
  }
  return app::Theme::Dark;
}
}  // namespace

app::Theme preferredApplicationTheme() noexcept { return readTheme("AppsUseLightTheme"); }
app::Theme preferredShellTheme() noexcept { return readTheme("SystemUsesLightTheme"); }
}  // namespace uwf::windows
