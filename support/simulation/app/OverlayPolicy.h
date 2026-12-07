// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include "application/overlay/contracts/OverlayPolicy.h"

namespace uwf::simulation::application {
inline app::OverlayPolicySnapshot diskPersistentPolicy() {
  app::OverlayPolicySnapshot policy;
  policy.transportAvailable = true;
  policy.current.filterEnabled = app::PolicyObservation<bool>::available(true);
  policy.next.filterEnabled = policy.current.filterEnabled;
  policy.current.overlayType = app::PolicyObservation<std::int64_t>::available(1);
  policy.next.overlayType = policy.current.overlayType;
  policy.current.flags = app::PolicyObservation<app::OverlayFlags>::available(app::OverlayFlags{3});
  policy.next.flags = policy.current.flags;
  policy.resetPersistentState = app::PolicyObservation<std::int64_t>::available(0);
  return policy;
}
}  // namespace uwf::simulation::application
