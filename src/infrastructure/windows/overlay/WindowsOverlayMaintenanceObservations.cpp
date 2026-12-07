// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/overlay/WindowsOverlayMaintenanceObservations.h"

#include <QStringList>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "application/operations/contracts/OperationError.h"
#include "infrastructure/uwf/windows/RuntimeAdmissionFacts.h"
#include "infrastructure/windows/power/WindowsHibernationCapabilities.h"

namespace uwf::windows {
app::OverlayMaintenanceReadOnlyPorts windowsOverlayMaintenanceObservations(std::shared_ptr<const app::VolumeRepository> volumes) {
  if (!volumes) throw std::invalid_argument("Overlay maintenance observations require a volume repository");
  app::OverlayMaintenanceReadOnlyPorts result;
  result.hibernationCapabilities = readWindowsHibernationCapabilities;
  result.hormVolumeProtection = [volumes = std::move(volumes)](const std::stop_token stop) {
    const auto observation = readHormVolumeProtectionDetails({stop});
    if (const auto failure = std::get_if<compat::Failure>(&observation)) throw compat::Error(*failure);
    const auto& observed = std::get<HormVolumeProtectionDetails>(observation);
    app::OverlayHormVolumeProtection value{observed.allProtected, {}, {}};
    value.blockedVolumes = app::resolveBlockedHormVolumes(
        observed.unprotectedVolumes,
        [&] {
          if (stop.stop_requested()) throw app::OperationError(std::make_error_code(std::errc::operation_canceled), "HORM volume observation");
        },
        [&](const std::string& path) { return volumes->mountedPaths(path); }, value.detailError);
    return value;
  };
  return result;
}
}  // namespace uwf::windows
