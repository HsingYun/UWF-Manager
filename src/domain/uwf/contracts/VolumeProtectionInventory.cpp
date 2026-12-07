// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "domain/uwf/contracts/VolumeProtectionInventory.h"

#include "domain/uwf/contracts/Backend.h"

namespace uwf::compat {
void VolumeProtectionInventory::recordAdmission(const std::string& volume, VolumeAdmissionResult observation, const bool systemPartition) {
  if (auto* failure = std::get_if<Failure>(&observation)) {
    if (failure->kind == ErrorKind::Canceled) throw Error(std::move(*failure));
    failure->message = volumePath(volume) + ": " + failure->message;
    if (!systemPartition) {
      if (!std::holds_alternative<Failure>(scope)) scope = std::move(*failure);
      return;
    }
    // Its identity establishes membership independently of the admission
    // needed to create a new registration. Existing registrations remain usable.
    warnings.push_back(std::move(failure->message));
  } else {
    const auto admission = std::get<VolumeAdmission>(observation);
    admissions.emplace(volume, admission);
    if (!systemPartition && !admission.protectionEligible) return;
  }
  if (auto* members = std::get_if<std::vector<std::string>>(&scope)) members->push_back(volume);
}

}  // namespace uwf::compat
