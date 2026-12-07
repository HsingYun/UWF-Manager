// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "EnhancedMode.h"

namespace uwf::simulation::application {

app::EnhancedModeStatus completeEnhancedModeStatus() {
  return {.state = app::EnhancedModeState::Enabled,
          .service =
              app::EnhancedModeServiceObservation{
                  .exists = true,
                  .registryPresent = true,
                  .config = {.ownProcess = true,
                             .automaticStart = true,
                             .startupDisabled = false,
                             .localSystemAccount = true,
                             .executableMatches = true,
                             .preshutdownTimeoutConfigured = true,
                             .requiredPrivilegesConfigured = true},
                  .runtime = {.running = true, .preshutdownAccepted = true},
                  .serviceName = QStringLiteral("UWFManagerEnhanced"),
                  .executablePath = QStringLiteral(R"(C:\Program Files\UWF Manager\Service\UWF.exe)"),
              },
          .agentState = app::EnhancedModeAgentState::Unobserved,
          .statusReadError = {}};
}

}  // namespace uwf::simulation::application
