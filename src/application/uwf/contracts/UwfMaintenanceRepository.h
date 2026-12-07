// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "application/operations/contracts/OperationError.h"
#include "application/power/contracts/PowerTypes.h"
#include "application/staging/contracts/AutomaticCommitDisposition.h"
#include "application/uwf/contracts/UwfCapability.h"
#include "domain/uwf/model/UwfModel.h"

namespace uwf::app {

// Admission failures throw. Values are successful observations of whether
// persistence needs an explicit UWF commit in this session and whether
// exclusions can be trusted to bypass writes (false when OverlayFlags is
// unsupported or ROM is active).
struct CommitRequirement {
  bool requiresCommit = false;
  bool exclusionsBypassWrites = true;

  [[nodiscard]] static constexpr CommitRequirement alreadyPersistent() noexcept { return {false, true}; }
  [[nodiscard]] static constexpr CommitRequirement requiresUwfCommit(const bool exclusionsBypass = true) noexcept { return {true, exclusionsBypass}; }
  constexpr bool operator==(const CommitRequirement&) const = default;
};

// A prepared target keeps its stable UWF identity for the entire batch. Each
// commit validates admission from global state immediately before dispatch.
class UwfVolumeTarget {
 public:
  virtual ~UwfVolumeTarget() = default;
  [[nodiscard]] virtual const core::VolumeRecord& volume() const = 0;
  [[nodiscard]] virtual std::vector<std::string> exclusions() const = 0;
  virtual WriteEffect commitFile(const std::string& path) const = 0;
  virtual WriteEffect commitFileDeletion(const std::string& path) const = 0;
};

// A Current registry maintenance target. It cannot edit Next configuration.
class UwfRegistryMaintenanceTarget {
 public:
  virtual ~UwfRegistryMaintenanceTarget() = default;
  [[nodiscard]] virtual std::vector<std::string> exclusions() const = 0;
  // Use the published SYSTEM\Select\Current for driver CurrentControlSet translation.
  // Unavailable observations throw; do not infer a set number from a key name.
  [[nodiscard]] virtual std::uint32_t currentControlSet() const = 0;
  virtual WriteEffect commit(const std::string& key, const std::string& valueName) const = 0;
  // nullopt selects a key. A present empty name is unsupported; it must never
  // be collapsed into whole-key deletion.
  virtual WriteEffect commitDeletion(const std::string& key, const std::optional<std::string>& valueName) const = 0;
  // Historical deletion reconciliation (e.g., batch persistence of prior deletions)
  // must reject FullCommit under the write lock rather than deleting from the live hive.
  virtual WriteEffect commitHistoricalDeletion(const std::string& key, const std::optional<std::string>& valueName) const {
    return commitDeletion(key, valueName);
  }
};

// Semantic maintenance port. Reads throw on failure; prepared operations own
// their dependencies. Backend selection remains inside the compatibility service.
class UwfMaintenanceRepository {
 public:
  virtual ~UwfMaintenanceRepository() = default;
  // Live host UWF availability from the authoritative UWF state snapshot/probe.
  [[nodiscard]] virtual UwfCapability uwfCapability() const { return UwfCapability::Available; }
  // Admission for existing visible content. AlreadyPersistent applies only when
  // Current UWF is off or the target is unprotected. Active protected targets
  // reject HORM and loaded ROM; Next options and FullCommit do not prove that
  // historical data reached storage. Missing required facts throw.
  [[nodiscard]] virtual CommitRequirement fileCommitRequirement(const std::string& volumeId) const = 0;
  [[nodiscard]] virtual CommitRequirement registryCommitRequirement() const = 0;
  // Explicit registry deletion under ROM + FullCommit can delete directly from
  // the live hive. Ordinary commits and historical reconciliation keep using
  // registryCommitRequirement().
  [[nodiscard]] virtual CommitRequirement registryDeletionCommitRequirement() const { return registryCommitRequirement(); }
  // Automatic handling distinguishes persistent targets, paused modes and those
  // requiring a durability check. It does not relax explicit commit admission.
  [[nodiscard]] virtual AutomaticCommitDisposition automaticFileCommitDisposition(const std::string& volumeId) const = 0;
  // Publish one fresh read-only observation before a final automatic decision.
  // In-memory repositories may already expose live facts; production overrides
  // this boundary to refresh Current, Next and runtime together or fail.
  virtual void refreshAutomaticCommitState(const std::stop_token stop = {}) const {
    if (stop.stop_requested())
      throw OperationError(std::make_error_code(std::errc::operation_canceled), "Automatic commit refresh canceled", WriteEffect::None);
  }
  // Admit a new host registry mutation before it occurs. Current UWF off,
  // unprotected system storage or FullCommit make that new write direct.
  // This is not evidence that existing overlay values or deletions are durable;
  // historical reconciliation must use registryCommitRequirement instead.
  [[nodiscard]] virtual CommitRequirement registryWriteRequirement() const = 0;
  [[nodiscard]] virtual std::vector<std::shared_ptr<UwfVolumeTarget>> prepareVolumeTargets() const = 0;
  [[nodiscard]] virtual std::shared_ptr<UwfRegistryMaintenanceTarget> prepareRegistryMaintenance() const = 0;
  [[nodiscard]] virtual std::vector<std::string> nextRegistryExclusions() const = 0;
  virtual void addNextRegistryExclusion(const std::string& key) const = 0;
  // Whether Next registry exclusions can be relied on to bypass writes after reboot
  // (false when OverlayFlags is unsupported by the active transport).
  [[nodiscard]] virtual bool supportsNextExclusionDurability() const { return true; }
  // Validate the requested power capability before preshutdown coordination.
  [[nodiscard]] virtual std::function<void()> preparePowerAction(PowerAction action) const = 0;
};

}  // namespace uwf::app
