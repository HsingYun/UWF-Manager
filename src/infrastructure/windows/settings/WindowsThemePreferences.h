// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "application/settings/UiPreferences.h"

namespace uwf::windows {
[[nodiscard]] app::Theme preferredApplicationTheme() noexcept;
[[nodiscard]] app::Theme preferredShellTheme() noexcept;
}  // namespace uwf::windows
