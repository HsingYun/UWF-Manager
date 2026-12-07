// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 HsingYun (iakext@gmail.com)
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "application/configuration/editing/ConfigurationEditSession.h"
#include "presentation/viewmodels/configuration/GlobalConfigurationViewModel.h"
#include "presentation/viewmodels/configuration/OverlayAdvancedViewModel.h"
#include "presentation/viewmodels/configuration/VolumeConfigurationViewModel.h"

namespace uwf::presentation {

struct ConfigurationSnapshotUsage {
  bool project = true;
  bool sampled = true;
  std::optional<std::string> error{};
};

class ConfigurationViewModel final : public QObject {
  Q_OBJECT
 public:
  using SnapshotUsage = ConfigurationSnapshotUsage;
  explicit ConfigurationViewModel(uint32_t totalRamMb, std::function<bool()> stagingData = {}, QString systemDrive = {}, app::DriveResolver resolveDrive = {},
                                  std::shared_ptr<const app::FileBrowser> files = {}, QObject* parent = nullptr,
                                  std::shared_ptr<app::OverlayMaintenanceEditor> maintenance = {});
  [[nodiscard]] app::ConfigurationEditSession& editSession() { return m_edit; }
  [[nodiscard]] const app::ConfigurationEditSession& editSession() const { return m_edit; }
  [[nodiscard]] const std::shared_ptr<GlobalConfigurationViewModel>& global() const { return m_global; }
  [[nodiscard]] const std::shared_ptr<OverlayAdvancedViewModel>& overlayPolicy() const { return m_overlayPolicy; }
  void reconcileApplied(const app::ConfigurationChanges& requested, const app::ConfigurationApplyResult& result) { m_edit.reconcileApplied(requested, result); }
  std::shared_ptr<VolumeConfigurationViewModel> addVolume(const core::VolumeInfo& volume, bool hostsRegistry,
                                                          std::shared_ptr<OverlayMaintenanceViewModel> maintenance = {});
  void clearVolumes();
  void resetSnapshot(const core::UwfSnapshot& snapshot, const app::OverlayPolicySnapshot& policy = {},
                     app::ConfigurationEditSession::SnapshotMode mode = app::ConfigurationEditSession::SnapshotMode::Refresh, const SnapshotUsage& usage = {});
  void discardChanges(const core::UwfSnapshot& snapshot, const app::OverlayPolicySnapshot& policy = {}) {
    resetSnapshot(snapshot, policy, app::ConfigurationEditSession::SnapshotMode::Discard, {.project = false});
  }
  void setEditingAllowed(bool allowed) { m_edit.setEditingAllowed(allowed); }
  void setCommitContext(VolumeConfigurationViewModel::CommitContext context);
  void retranslate();
  void refreshStagingConstraints();
  void setStagedEntries(QList<app::FileStagingEntry> entries);
  [[nodiscard]] std::shared_ptr<VolumeConfigurationViewModel> volume(const QString& volumeKey) const;
  [[nodiscard]] const std::vector<std::shared_ptr<VolumeConfigurationViewModel>>& volumes() const { return m_volumes; }
  [[nodiscard]] app::ConfigurationChanges pendingConfiguration() const { return m_edit.pendingConfiguration(); }
  [[nodiscard]] app::ImportOperation prepareImport() const { return m_edit.prepareImport(); }

 signals:
  void pendingChanged();

 private:
  void updateDraft(std::function<void()> work);
  app::ConfigurationEditSession m_edit;
  std::shared_ptr<GlobalConfigurationViewModel> m_global;
  std::shared_ptr<OverlayAdvancedViewModel> m_overlayPolicy;
  std::vector<std::shared_ptr<VolumeConfigurationViewModel>> m_volumes;
  QList<app::FileStagingEntry> m_stagedEntries;
  VolumeConfigurationViewModel::CommitContext m_commitContext;
  std::uint64_t m_volumeGeneration = 0;
};

}  // namespace uwf::presentation
