// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <functional>
#include <optional>
#include <string>

#include "domain/uwf/contracts/Backend.h"
#include "domain/uwf/contracts/VolumeProtectionInventory.h"

namespace uwf::compat {
struct UwfStateEnvironment {
  std::function<bool()> isAdministrator;
  std::function<bool()> hiberFileExists;
  std::function<std::optional<std::string>()> systemVolumeId{};
  std::function<Response(const Context&)> romDisposition{};
  std::function<Response(const Context&)> hormVolumeProtection{};
  std::function<Response(const Context&)> capturedSettingsAvailable{};
  std::function<Response(const Context&)> shutdownPrivilegeAvailable{};
  std::function<ServicingAdmissionResult(const Context&)> servicingAdmission{};
  // One complete observation owns both bulk scope and per-volume admission.
  std::function<VolumeProtectionInventory(bool, const Context&)> volumeProtectionInventory{};
  std::function<std::uint32_t()> currentControlSet{};
};
}  // namespace uwf::compat
