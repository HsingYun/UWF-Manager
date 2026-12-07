// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "composition/uwf/SystemUwf.h"

#include <vector>

#include "application/uwf/UwfStateRefresh.h"
#include "application/uwf/adapters/UwfReadState.h"
#include "composition/uwf/UwfSession.h"
#include "infrastructure/uwf/routing/FallbackUwf.h"
#include "infrastructure/uwf/windows/csp/CspUwfBackend.h"
#include "infrastructure/uwf/windows/environment/WindowsConfigurationEnvironment.h"
#include "infrastructure/uwf/windows/native/NativeUwfBackend.h"
#include "infrastructure/uwf/windows/wmi/WmiUwfBackend.h"
#include "infrastructure/windows/management/ManagementMta.h"
#include "infrastructure/windows/management/wmi/MtaWmiOperations.h"
#include "infrastructure/windows/management/wmi/WmiRuntime.h"
#include "infrastructure/windows/storage/WindowsVolumeRepository.h"

namespace uwf::composition {
namespace {
std::shared_ptr<windows::backends::WmiUwfBackend> wmiBackend(windows::backends::WmiUwfBackend::Accessor session) {
  auto transport = windows::wmi::mtaWmiOperations(std::move(session), windows::managementMtaExecutor(), &windows::longRunningManagementMtaExecutor);
  return std::make_shared<windows::backends::WmiUwfBackend>([transport = std::move(transport)]() -> windows::wmi::WmiOperations& { return *transport; });
}
}  // namespace
std::shared_ptr<compat::Uwf> uwfWithStateRefresh(std::shared_ptr<compat::UwfTransport> system, const compat::UwfStateEnvironment& environment,
                                                 std::shared_ptr<const app::VolumeRepository> volumes, const compat::Context& context) {
  auto operations =
      makeUwfSession(std::move(system), [environment](const compat::UwfTransport& transport, compat::UwfStateFacts& state, const compat::Context& context) {
        return app::readUwfState(transport, state, context, [&](const app::ReadUwfEnvironment& read) { read(environment); });
      });
  if (volumes) app::initializeUwfState(*operations, *volumes, context);
  return operations;
}
std::shared_ptr<compat::Uwf> createSystemUwf(const compat::Context& context, const bool eagerRefresh) {
  if (context.stop.stop_requested()) throw compat::Error({compat::ErrorKind::Canceled, compat::Effect::None, "Initial UWF refresh canceled", {}});
  return uwfWithStateRefresh(std::make_shared<compat::FallbackUwf>(std::vector<std::shared_ptr<compat::Backend>>{
                                 wmiBackend(&windows::wmi::embeddedWmiSession), std::make_shared<windows::backends::CspUwfBackend>(),
                                 std::make_shared<windows::backends::NativeUwfBackend>()}),
                             windows::windowsConfigurationEnvironment(), eagerRefresh ? windows::systemVolumeRepository() : nullptr, context);
}
}  // namespace uwf::composition
