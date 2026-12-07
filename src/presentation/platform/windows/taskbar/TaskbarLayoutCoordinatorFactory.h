// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "presentation/platform/windows/taskbar/TaskbarLayoutCoordinator.h"

namespace uwf::ui {
[[nodiscard]] std::unique_ptr<TaskbarLayoutCoordinator> createDefaultTaskbarLayoutCoordinator(bool taskbarHubSupported,
                                                                                              TaskbarLayoutCoordinator::DetachObserver detachObserver);
}  // namespace uwf::ui
