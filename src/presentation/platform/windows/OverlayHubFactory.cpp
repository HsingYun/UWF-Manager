// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "presentation/views/overlay/coordination/OverlayHubFactory.h"

#include <memory>

#include "presentation/platform/windows/taskbar/OverlayTaskbarWidget.h"
#include "presentation/views/overlay/coordination/OverlayHub.h"
#include "presentation/views/overlay/hud/OverlayFloatingWidget.h"

namespace uwf::ui {

std::unique_ptr<OverlayHub> createDefaultOverlayHub(const bool taskbarHubSupported) {
  auto hub = std::make_unique<OverlayHub>();
  hub->registerView(std::make_unique<OverlayTaskbarWidget>(taskbarHubSupported));
  hub->registerView(std::make_unique<OverlayFloatingWidget>());
  return hub;
}

}  // namespace uwf::ui
