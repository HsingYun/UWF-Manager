// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "domain/uwf/contracts/BackendObservations.h"

namespace uwf::compat {
struct VolumeProtectionInventory {
  std::variant<std::vector<std::string>, Failure> scope;
  std::map<std::string, VolumeAdmission> admissions;
  // Populated when currentFilter is true and every enumerated volume yielded a
  // complete HORM protection observation in the same IOCTL pass.
  std::optional<std::vector<std::string>> hormUnprotectedVolumes{};
  std::vector<std::string> warnings{};
  void recordAdmission(const std::string& volume, VolumeAdmissionResult observation, bool systemPartition = false);
};
}  // namespace uwf::compat
