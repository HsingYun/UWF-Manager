// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <QPointer>
#include <cstdint>
#include <deque>
#include <optional>
#include <stop_token>

#include "application/configuration/editing/ConfigurationEditSession.h"
#include "application/configuration/editing/GlobalConfigurationEditor.h"
#include "application/configuration/volumes/VolumeConfigurationEditor.h"
#include "domain/uwf/policies/ConfigurationModePolicy.h"

namespace uwf::app {
struct ConfigurationEditSession::Reset {
  SnapshotMode mode;
  core::UwfSnapshot snapshot;
  OverlayPolicySnapshot policy;
  std::function<void(const core::UwfSnapshot&)> afterInstall;
};
struct ConfigurationEditSession::State {
  std::shared_ptr<GlobalConfigurationState> global;
  std::vector<std::shared_ptr<VolumeConfigurationState>> volumes;
  std::shared_ptr<GlobalConfigurationEditor> globalEditor;
  std::shared_ptr<ExclusionEditor> registryEditor;
  std::vector<std::shared_ptr<VolumeConfigurationEditor>> volumeEditors, identityEditors;
  QPointer<ConfigurationEditSession> owner;
  [[nodiscard]] auto editors() const {
    auto result = volumeEditors;
    result.insert(result.end(), identityEditors.begin(), identityEditors.end());
    return result;
  }
  QString systemDrive;
  std::string systemVolumeId;
  DriveResolver resolveDrive;
  std::shared_ptr<const FileBrowser> files;
  std::shared_ptr<OverlayPolicyEditor> policy = std::make_shared<OverlayPolicyEditor>();
  std::shared_ptr<OverlayMaintenanceEditor> maintenance;
  // A single write-to-observation transition. Drafts own edits again after the
  // next successful reset; rebuilding their replaceable volume views cannot
  // consume an unfinished reviewed target. Maintenance drafts remain owned by
  // OverlayMaintenanceEditor.
  struct PendingRebase {
    core::PendingChanges settings;
    OverlayPolicyDelta overlayPolicy;
  };
  std::optional<PendingRebase> pendingRebase;
  std::deque<Reset> resets;
  // Replacing volumes invalidates only their captured notification recipients.
  // A newer observation also supersedes the global/registry/policy snapshot.
  std::uint64_t volumeGeneration = 0;
  std::uint64_t observationGeneration = 0;
  std::uint64_t editRevision = 0;
  bool active = true;
  bool editingAllowed = true;
  bool snapshotEditable = true;
  core::ConfigurationWriteRestriction configurationRestriction = core::ConfigurationWriteRestriction::None;
  bool resetting = false;
};

struct ConfigurationEditSession::Publication {
  explicit Publication(std::shared_ptr<State> owner);
  void resume();
  void publishAvailability();
  bool publishSnapshot(bool maintenanceChanged);
  std::shared_ptr<State> state;
  std::uint64_t volumeGeneration, observationGeneration;
  std::shared_ptr<GlobalConfigurationEditor> global;
  std::shared_ptr<OverlayPolicyEditor> policy;
  std::shared_ptr<ExclusionEditor> registry;
  std::vector<std::shared_ptr<VolumeConfigurationEditor>> volumes;
  GlobalConfigurationEditor::Update globalUpdate;
  OverlayPolicyEditor::Update policyUpdate;
  ExclusionEditor::Update registryUpdate;
  OverlayMaintenanceEditor::Update maintenanceUpdate;
  std::vector<VolumeConfigurationEditor::Update> volumeUpdates;
};
}  // namespace uwf::app
