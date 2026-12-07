// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "infrastructure/windows/registry/RegistryCommitPlan.h"

#include "foundation/logging/Log.h"
#include "infrastructure/windows/registry/RegistryKey.h"

namespace uwf::windows {

std::vector<app::RegistryCommitTarget> planRegistryTreeCommit(const std::string& key) {
  std::vector<app::RegistryCommitTarget> targets;
  for (const auto& current : regkey::collectKeyTree(key)) {
    const auto names = regkey::valueNames(current);
    if (names.empty() && !regkey::hasSubkeys(current)) UWF_LOG_W("registry") << "UWF cannot commit an empty registry key: " << current;
    for (const auto& valueName : names) targets.push_back({current, valueName});
  }
  return targets;
}

std::vector<app::RegistryCommitTarget> planRegistryTreeDeletion(const std::string& key) {
  std::vector<app::RegistryCommitTarget> targets;
  for (const auto& current : regkey::collectKeyTree(key)) targets.push_back(app::RegistryCommitTarget::wholeKey(current));
  return targets;
}

}  // namespace uwf::windows
