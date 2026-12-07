// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

namespace uwf::windows {
// This launches only the fixed interactive or tray entry, never CLI commands.
// A canceled UAC request returns failure without starting a desktop application.
[[nodiscard]] int relaunchUiElevated(bool quiet);
}  // namespace uwf::windows
