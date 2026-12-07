// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <memory>
#include <utility>

#include "composition/uwf/SystemUwf.h"
#include "infrastructure/uwf/windows/wmi/WmiUwfBackend.h"
#include "infrastructure/windows/management/ManagementMta.h"
#include "infrastructure/windows/management/wmi/MtaWmiOperations.h"

namespace uwf::test::windows {
// Explicit transport injection is isolated: a test WMI transport never falls
// through into the host machine's other backends. Its accessor resolves the
// session in the executing MTA; COM interface pointers are not copied from STA.
[[nodiscard]] inline std::shared_ptr<compat::Uwf> wmiUwf(uwf::windows::wmi::WmiOperations& session, compat::UwfStateEnvironment environment = {}) {
  auto transport = uwf::windows::wmi::mtaWmiOperations(session.threadAccessor(), uwf::windows::managementMtaExecutor(),
                                                       &uwf::windows::longRunningManagementMtaExecutor);
  auto backend = std::make_shared<uwf::windows::backends::WmiUwfBackend>(
      [transport = std::move(transport)]() -> uwf::windows::wmi::WmiOperations& { return *transport; });
  return composition::uwfWithStateRefresh(std::move(backend), environment);
}
}  // namespace uwf::test::windows
