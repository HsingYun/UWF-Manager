// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

namespace uwf::composition {

// Runs the Windows SCM enhanced-mode service host after process DLL/crash initialization and before QApplication.
int runEnhancedModeService();

}  // namespace uwf::composition
