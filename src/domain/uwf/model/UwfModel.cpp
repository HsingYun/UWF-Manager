// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#include "domain/uwf/model/UwfModel.h"

#include <algorithm>
#include <ranges>

#include "foundation/text/StringUtil.h"

namespace uwf::core {

void sortUniqueExclusions(std::vector<std::string>& items) {
  std::stable_sort(items.begin(), items.end(), lessAsciiInsensitive);
  // Deduplication must use the same equivalence as sorting.
  const auto dup = std::ranges::unique(items, [](const auto& left, const auto& right) { return equalAsciiInsensitive(left, right); });
  items.erase(dup.begin(), dup.end());
}

void sortSnapshot(UwfSnapshot& snapshot) {
  for (auto& v : snapshot.current.fileExclusions | std::views::values) std::ranges::sort(v, lessAsciiInsensitiveCanonical);
  for (auto& v : snapshot.next.fileExclusions | std::views::values) std::ranges::sort(v, lessAsciiInsensitiveCanonical);
  std::ranges::sort(snapshot.current.registryExclusions, lessAsciiInsensitiveCanonical);
  std::ranges::sort(snapshot.next.registryExclusions, lessAsciiInsensitiveCanonical);
}

bool PendingChanges::empty() const { return count() == 0; }

std::size_t PendingChanges::count() const {
  std::size_t n = 0;
  if (setFilterEnabled) ++n;
  if (setOverlay.type) ++n;
  if (setOverlay.maximumSizeMb) ++n;
  if (setOverlay.warningThresholdMb) ++n;
  if (setOverlay.criticalThresholdMb) ++n;
  n += volumeProtect.size();
  n += volumeBindings.size();
  for (const auto& kv : addFileExclusions) n += kv.second.size();
  for (const auto& kv : removeFileExclusions) n += kv.second.size();
  n += addRegistryExclusions.size();
  n += removeRegistryExclusions.size();
  if (setPersistDomainSecretKey) ++n;
  if (setPersistTSCAL) ++n;
  return n;
}

void PendingChanges::clear() {
  setFilterEnabled.reset();
  setOverlay = {};
  volumeProtect.clear();
  volumeBindings.clear();
  addFileExclusions.clear();
  removeFileExclusions.clear();
  addRegistryExclusions.clear();
  removeRegistryExclusions.clear();
  setPersistDomainSecretKey.reset();
  setPersistTSCAL.reset();
}

}  // namespace uwf::core
