// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <vector>

#include "application/registry/contracts/RegistryCommitTypes.h"
#include "application/uwf/contracts/UwfMaintenanceRepository.h"

namespace uwf::app {

class RegistryBatchCommitter final {
 public:
  explicit RegistryBatchCommitter(std::shared_ptr<UwfMaintenanceRepository> repository);

  [[nodiscard]] RegistryCommitResult commit(const std::vector<RegistryCommitTarget>& targets) const;
  // Persist a postorder deletion plan through UWF registry deletion commit
  // (which deletes both Current and persistent entries while the Current key
  // still exists). Ordinary exclusions or unprotected storage allow subsequent
  // live deletion to be durable directly; management-only exclusions fail explicitly.
  [[nodiscard]] RegistryCommitResult persistDeletions(const std::vector<RegistryCommitTarget>& targets) const;

 private:
  std::shared_ptr<UwfMaintenanceRepository> m_registry;
};

}  // namespace uwf::app
